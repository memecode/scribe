#if !defined(_WIN32)
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#endif

#include "lgi/common/Lgi.h"
#include "lgi/common/Error.h"
#include "lgi/common/Lgi.h"
#include "lgi/common/SharedMemory.h"
#include "lgi/common/SubProcess.h"
#include "lgi/common/Thread.h"
#include "lgi/common/Net.h"

#include "Scribe.h"
#include "ScribeIpc.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <map>
#include <memory>
#include <system_error>
#include <thread>
#include <utility>
#if !WINNATIVE
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef LINUX
#include "ScribeIpcArgs.h"
#endif

namespace
{
	std::string FileIdentity(uint64_t device, uint64_t file)
	{
		const char digits[] = "0123456789abcdef";
		std::string result(32, '0');
		for (int i = 15; i >= 0; --i)
		{
			result[i] = digits[device & 15];
			device >>= 4;
			result[i + 16] = digits[file & 15];
			file >>= 4;
		}
		return result;
	}

	#if !WINNATIVE
	std::mutex ProfileLocksMutex;
	std::map<std::string, std::string> ProfileLocks;

	bool PrivateParentPath(const std::string &path, std::string &error)
	{
		if (path.empty() || path[0] != '/')
		{
			error = "IPC path must be absolute";
			return false;
		}
		auto lastSlash = path.find_last_of('/');
		if (lastSlash == path.size() - 1)
		{
			error = "Invalid IPC filename";
			return false;
		}
		std::string directory = "/";
		size_t pos = 1;
		for (;;)
		{
			struct stat parent;
			if (lstat(directory.c_str(), &parent) < 0 ||
				!S_ISDIR(parent.st_mode) ||
				(parent.st_uid != geteuid() && parent.st_uid != 0) ||
				((parent.st_mode & 0022) && !(parent.st_mode & S_ISVTX)))
			{
				error = "IPC directory is not safely owned or protected";
				return false;
			}
			if (pos > lastSlash)
				break;
			auto end = path.find('/', pos);
			if (end == std::string::npos || end > lastSlash)
				break;
			auto component = path.substr(pos, end - pos);
			if (component.empty() || component == "." || component == "..")
			{
				error = "IPC path is not canonical";
				return false;
			}
			if (directory.size() > 1)
				directory += '/';
			directory += component;
			pos = end + 1;
		}
		return true;
	}
	#endif

	class ProfileLock
	{
		std::string Identity;
		#if WINNATIVE
		HANDLE Handle = INVALID_HANDLE_VALUE;
		OVERLAPPED Offset = {};
		#else
		int Handle = -1;
		std::string RegisteredPath;
		#endif

		void CloseUnregistered()
		{
			#if WINNATIVE
			if (Handle != INVALID_HANDLE_VALUE)
			{
				CloseHandle(Handle);
				Handle = INVALID_HANDLE_VALUE;
			}
			#else
			if (Handle >= 0)
			{
				close(Handle);
				Handle = -1;
			}
			#endif
		}

	public:
		enum class Result { Acquired, Busy, Error };

		ProfileLock() = default;
		ProfileLock(const ProfileLock &) = delete;
		ProfileLock &operator=(const ProfileLock &) = delete;
		~ProfileLock() { Release(); }

		Result Acquire(const std::string &path, std::string &error)
		{
			error.clear();
			#if WINNATIVE
			if (Handle != INVALID_HANDLE_VALUE)
			#else
			if (Handle >= 0)
			#endif
			{
				error = "Profile lock is already held";
				return Result::Error;
			}
			if (path.empty() || path.find('\0') != std::string::npos)
			{
				error = "Invalid profile lock path";
				return Result::Error;
			}
			Identity.clear();

			#if WINNATIVE
			auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
											  path.c_str(), -1, nullptr, 0);
			if (!length)
			{
				error = "Invalid UTF-8 profile lock path";
				return Result::Error;
			}
			std::vector<wchar_t> wide(length);
			if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
									 path.c_str(), -1, wide.data(), length))
			{
				error = "Unable to convert profile lock path";
				return Result::Error;
			}
			Handle = CreateFileW(wide.data(), GENERIC_READ | GENERIC_WRITE,
								 FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
								 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
			if (Handle == INVALID_HANDLE_VALUE)
			{
				error = "Unable to open profile lock: Windows error " + std::to_string(GetLastError());
				return Result::Error;
			}
			BY_HANDLE_FILE_INFORMATION info;
			if (!GetFileInformationByHandle(Handle, &info) ||
				GetFileType(Handle) != FILE_TYPE_DISK ||
				(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
				info.nNumberOfLinks != 1)
			{
				error = "Profile lock must be a regular file with one link";
				Release();
				return Result::Error;
			}
			Identity = FileIdentity(info.dwVolumeSerialNumber,
				(uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow);
			if (!LockFileEx(Handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
							0, 1, 0, &Offset))
			{
				auto code = GetLastError();
				Release();
				if (code == ERROR_LOCK_VIOLATION)
					return Result::Busy;
				error = "Unable to lock profile: Windows error " + std::to_string(code);
				return Result::Error;
			}
			#else
			#ifndef O_NOFOLLOW
			error = "This platform cannot securely open the profile lock";
			return Result::Error;
			#else
			std::lock_guard<std::mutex> registryGuard(ProfileLocksMutex);
			auto existing = ProfileLocks.find(path);
			if (existing != ProfileLocks.end())
			{
				Identity = existing->second;
				return Result::Busy;
			}
			if (!PrivateParentPath(path, error))
				return Result::Error;
			int flags = O_RDWR | O_CREAT | O_NOFOLLOW;
			#ifdef O_CLOEXEC
			flags |= O_CLOEXEC;
			#endif
			Handle = open(path.c_str(), flags, 0600);
			if (Handle < 0)
			{
				error = "Unable to open profile lock: " + std::string(strerror(errno));
				return Result::Error;
			}
			struct stat info;
			if (fstat(Handle, &info) != 0)
			{
				error = "Unable to inspect profile lock: " + std::string(strerror(errno));
				CloseUnregistered();
				return Result::Error;
			}
			if (!S_ISREG(info.st_mode) || info.st_uid != geteuid() ||
				info.st_nlink != 1 || (info.st_mode & 0777) != 0600)
			{
				error = "Profile lock must be a private regular file owned by this user";
				CloseUnregistered();
				return Result::Error;
			}
			Identity = FileIdentity(static_cast<uint64_t>(info.st_dev),
									static_cast<uint64_t>(info.st_ino));
			#ifndef O_CLOEXEC
			if (fcntl(Handle, F_SETFD, FD_CLOEXEC) < 0)
			{
				error = "Unable to protect profile lock handle: " + std::string(strerror(errno));
				CloseUnregistered();
				return Result::Error;
			}
			#endif
			struct flock lock = {};
			lock.l_type = F_WRLCK;
			lock.l_whence = SEEK_SET;
			lock.l_len = 1;
			int result;
			do
				result = fcntl(Handle, F_SETLK, &lock);
			while (result < 0 && errno == EINTR);
			if (result < 0)
			{
				auto code = errno;
				CloseUnregistered();
				if (code == EACCES || code == EAGAIN)
					return Result::Busy;
				error = "Unable to lock profile: " + std::string(strerror(code));
				return Result::Error;
			}
			RegisteredPath = path;
			ProfileLocks.emplace(path, Identity);
			#endif
			#endif
			return Result::Acquired;
		}

		const std::string &GetIdentity() const { return Identity; }

		void Release()
		{
			#if !WINNATIVE
			std::lock_guard<std::mutex> guard(ProfileLocksMutex);
			if (!RegisteredPath.empty())
				ProfileLocks.erase(RegisteredPath);
			RegisteredPath.clear();
			#endif
			CloseUnregistered();
		}

	};

	const uint8_t RequestMagic[] = {'S', 'I', 'P', 1};
	constexpr size_t RequestHeaderSize = 8;

	void AppendUInt32(ScribeIpc::Request::LFrame &out, size_t &offset, uint32_t value)
	{
		out[offset++] = value >> 24;
		out[offset++] = value >> 16;
		out[offset++] = value >> 8;
		out[offset++] = value;
	}

	bool ReadUInt32(const ScribeIpc::Request::LFrame &in, size_t &offset, uint32_t &value)
	{
		if (offset > in.Length() || in.Length() - offset < 4)
			return false;
		value = (uint32_t(in.ItemAt(offset)) << 24) |
				(uint32_t(in.ItemAt(offset + 1)) << 16) |
				(uint32_t(in.ItemAt(offset + 2)) << 8) |
				uint32_t(in.ItemAt(offset + 3));
		offset += 4;
		return true;
	}
}

void ScribeIpc::Request::Swap(Request &other)
{
	WorkingDirectory.Swap(other.WorkingDirectory);
	Arguments.Swap(other.Arguments);
}

bool ScribeIpc::Request::GetOption(const char *name, LString *value) const
{
	if (!name || !*name)
		return false;
	const size_t length = strlen(name);
	for (size_t i = 0; i < Arguments.Length(); ++i)
	{
		const auto &arg = Arguments.ItemAt(i);
		auto argument = arg.Get();
		auto argLength = arg.Length();
		if (!argLength || (argument[0] != '-' && argument[0] != '/'))
			continue;
		size_t start = 1;
		if (argument[0] == '-' && argLength > 1 && argument[1] == '-')
			start++;
		if (argLength - start < length ||
			strnicmp(argument + start, name, length) != 0)
			continue;
		size_t end = start + length;
		bool attached = end < argLength && argument[end] != '=';
		if (attached)
		{
			if (length != 1 || argument[0] != '-' || start != 1)
				continue;
			const char *longOptions[] = {"send", "noreg", "unittest", "upgrade_folders", "exit"};
			bool longOption = false;
			for (auto option : longOptions)
			{
				auto optionLength = strlen(option);
				if (argLength >= start + optionLength &&
					strnicmp(argument + start, option, optionLength) == 0 &&
					(argLength == start + optionLength || argument[start + optionLength] == '='))
				{
					longOption = true;
					break;
				}
			}
			if (longOption)
				continue;
		}
		if (value)
		{
			if (end < argLength)
				*value = argument + end + (argument[end] == '=');
			else if (i + 1 < Arguments.Length())
				*value = Arguments.ItemAt(i + 1);
			else
				value->Empty();
		}
		return true;
	}
	return false;
}

bool ScribeIpc::Request::Serialize(LFrame &frame, LError &error, bool write)
{
	error.Empty();
	if (write)
	{
		frame.Empty();
		if (!WorkingDirectory.Length() || Arguments.Length() > MaxArguments)
		{
			error.Set(LErrorInvalidParam, "Invalid working directory or argument count");
			return false;
		}

		size_t size = RequestHeaderSize + 4;
		auto addString = [&size](const LString &value)
		{
			if ((value.Length() && memchr(value.Get(), '\0', value.Length())) ||
				size > MaxRequestSize - 4 || value.Length() > MaxRequestSize - size - 4)
				return false;
			size += 4 + value.Length();
			return true;
		};
		if (!addString(WorkingDirectory))
		{
			error.Set(LErrorInvalidParam, "Working directory contains a NUL or exceeds request limits");
			return false;
		}
		for (size_t i = 0; i < Arguments.Length(); ++i)
		{
			if (!addString(Arguments.ItemAt(i)))
			{
				error.Set(LErrorInvalidParam, "Argument contains a NUL or exceeds request limits");
				return false;
			}
		}
		if (!frame.Length(size))
		{
			error.Set(LErrorNoMem, "Unable to allocate request frame");
			return false;
		}
		size_t offset = sizeof(RequestMagic);
		memcpy(frame.AddressOf(), RequestMagic, offset);
		AppendUInt32(frame, offset, static_cast<uint32_t>(size - RequestHeaderSize));
		auto appendString = [&frame, &offset](const LString &value)
		{
			AppendUInt32(frame, offset, static_cast<uint32_t>(value.Length()));
			if (value.Length())
			{
				memcpy(frame.AddressOf(offset), value.Get(), value.Length());
				offset += value.Length();
			}
		};
		appendString(WorkingDirectory);
		AppendUInt32(frame, offset, static_cast<uint32_t>(Arguments.Length()));
		for (size_t i = 0; i < Arguments.Length(); ++i)
			appendString(Arguments.ItemAt(i));
		return true;
	}

	if (frame.Length() < RequestHeaderSize || frame.Length() > MaxRequestSize ||
		memcmp(frame.AddressOf(), RequestMagic, sizeof(RequestMagic)) != 0)
	{
		error.Set(LErrorInvalidParam, "Invalid request header");
		return false;
	}
	size_t offset = sizeof(RequestMagic);
	uint32_t length;
	if (!ReadUInt32(frame, offset, length) || length != frame.Length() - RequestHeaderSize)
	{
		error.Set(LErrorInvalidParam, "Invalid request length");
		return false;
	}

	Request decoded;
	auto readString = [&frame, &offset, &error](LString &value)
	{
		uint32_t length;
		if (!ReadUInt32(frame, offset, length) || length > frame.Length() - offset)
			return false;
		auto data = reinterpret_cast<const char *>(frame.AddressOf()) + offset;
		if (length && memchr(data, '\0', length))
			return false;
		if (!(length ? value.Set(data, length) : value.Set("")))
		{
			error.Set(LErrorNoMem, "Unable to allocate request string");
			return false;
		}
		offset += length;
		return true;
	};
	uint32_t count;
	if (!readString(decoded.WorkingDirectory) || !decoded.WorkingDirectory.Length() ||
		!ReadUInt32(frame, offset, count) || count > MaxArguments ||
		count > (frame.Length() - offset) / 4)
	{
		if (!error)
			error.Set(LErrorInvalidParam, "Invalid request directory or argument count");
		return false;
	}
	for (uint32_t i = 0; i < count; ++i)
	{
		if (!readString(decoded.Arguments.New()))
		{
			if (!error)
				error.Set(LErrorInvalidParam, "Invalid request argument");
			return false;
		}
	}
	if (offset != frame.Length())
	{
		error.Set(LErrorInvalidParam, "Unexpected request data");
		return false;
	}
	Swap(decoded);
	return true;
}

#if !WINNATIVE
namespace
{
	#if WINNATIVE
	using NativeSocket = SOCKET;
	constexpr NativeSocket InvalidSocket = INVALID_SOCKET;

	struct WinsockContext
	{
		WSADATA Data = {};
		int Status = WSAStartup(MAKEWORD(2, 2), &Data);
		~WinsockContext() { if (!Status) WSACleanup(); }
	};

	bool InitializeSockets(std::string &error)
	{
		static WinsockContext context;
		if (!context.Status)
			return true;
		error = "Unable to initialize Winsock: " + std::to_string(context.Status);
		return false;
	}

	int SocketError() { return WSAGetLastError(); }
	bool SocketRetry(int code) { return code == WSAEINTR || code == WSAEWOULDBLOCK; }
	void CloseSocket(NativeSocket socket) { closesocket(socket); }
	std::string SocketErrorText(int code) { return "Windows socket error " + std::to_string(code); }

	bool ToWide(const std::string &text, std::wstring &wide, std::string &error)
	{
		auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, nullptr, 0);
		if (!length)
		{
			error = "Invalid UTF-8 path";
			return false;
		}
		std::vector<wchar_t> buffer(length);
		if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, buffer.data(), length))
		{
			error = "Unable to convert a path";
			return false;
		}
		wide.assign(buffer.data());
		return true;
	}

	bool CurrentUserSid(std::vector<uint8_t> &sid, std::string &error)
	{
		HANDLE token = nullptr;
		if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
		{
			error = "Unable to query the user token: " + std::to_string(GetLastError());
			return false;
		}
		DWORD length = 0;
		GetTokenInformation(token, TokenUser, nullptr, 0, &length);
		if (!length || GetLastError() != ERROR_INSUFFICIENT_BUFFER)
		{
			error = "Unable to size the user token: " + std::to_string(GetLastError());
			CloseHandle(token);
			return false;
		}
		std::vector<uint8_t> tokenData(length);
		if (!GetTokenInformation(token, TokenUser, tokenData.data(), length, &length))
		{
			error = "Unable to read the user token: " + std::to_string(GetLastError());
			CloseHandle(token);
			return false;
		}
		auto user = reinterpret_cast<TOKEN_USER *>(tokenData.data());
		auto sidLength = GetLengthSid(user->User.Sid);
		sid.resize(sidLength);
		bool copied = CopySid(sidLength, sid.data(), user->User.Sid) != 0;
		if (!copied)
			error = "Unable to copy the user SID: " + std::to_string(GetLastError());
		CloseHandle(token);
		return copied;
	}

	class SecureWindowsDirectory
	{
		HANDLE Handle = INVALID_HANDLE_VALUE;

	public:
		~SecureWindowsDirectory()
		{
			if (Handle != INVALID_HANDLE_VALUE)
				CloseHandle(Handle);
		}

		bool Open(const std::string &path, bool create, std::string &error)
		{
			std::wstring wide;
			std::vector<uint8_t> user;
			if (!ToWide(path, wide, error) || !CurrentUserSid(user, error))
				return false;

			if (create)
			{
				LPWSTR userText = nullptr;
				if (!ConvertSidToStringSidW(user.data(), &userText))
				{
					error = "Unable to format the user SID: " + std::to_string(GetLastError());
					return false;
				}
				std::wstring sddl = std::wstring(L"O:") + userText +
					L"D:P(A;OICI;FA;;;" + userText +
					L")(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
				LocalFree(userText);
				PSECURITY_DESCRIPTOR descriptor = nullptr;
				if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
						sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
				{
					error = "Unable to create IPC directory permissions: " + std::to_string(GetLastError());
					return false;
				}
				SECURITY_ATTRIBUTES attributes = {sizeof(attributes), descriptor, FALSE};
				bool created = CreateDirectoryW(wide.c_str(), &attributes) != 0;
				auto code = created ? ERROR_SUCCESS : GetLastError();
				LocalFree(descriptor);
				if (!created && code != ERROR_ALREADY_EXISTS)
				{
					error = "Unable to create IPC directory: " + std::to_string(code);
					return false;
				}
			}

			Handle = CreateFileW(wide.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES,
				FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
				FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
			if (Handle == INVALID_HANDLE_VALUE)
			{
				error = "Unable to open IPC directory: " + std::to_string(GetLastError());
				return false;
			}
			BY_HANDLE_FILE_INFORMATION info = {};
			if (!GetFileInformationByHandle(Handle, &info) ||
				!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
				(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
			{
				error = "IPC directory is not a real directory";
				return false;
			}
			PSID owner = nullptr;
			PACL dacl = nullptr;
			PSECURITY_DESCRIPTOR descriptor = nullptr;
			auto code = GetSecurityInfo(Handle, SE_FILE_OBJECT,
				OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
				&owner, nullptr, &dacl, nullptr, &descriptor);
			if (code != ERROR_SUCCESS)
			{
				error = "Unable to inspect IPC directory permissions: " + std::to_string(code);
				return false;
			}
			SECURITY_DESCRIPTOR_CONTROL control = 0;
			DWORD revision = 0;
			bool valid = owner && EqualSid(owner, user.data()) && dacl && IsValidAcl(dacl) &&
				GetSecurityDescriptorControl(descriptor, &control, &revision) &&
				(control & SE_DACL_PROTECTED);
			uint8_t systemSid[SECURITY_MAX_SID_SIZE], adminSid[SECURITY_MAX_SID_SIZE];
			DWORD systemLength = sizeof(systemSid), adminLength = sizeof(adminSid);
			valid = valid && CreateWellKnownSid(WinLocalSystemSid, nullptr, systemSid, &systemLength) &&
				CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, adminSid, &adminLength);
			ACL_SIZE_INFORMATION aclInfo = {};
			valid = valid && GetAclInformation(dacl, &aclInfo, sizeof(aclInfo), AclSizeInformation);
			for (DWORD i = 0; valid && i < aclInfo.AceCount; ++i)
			{
				void *raw = nullptr;
				if (!GetAce(dacl, i, &raw))
				{
					valid = false;
					break;
				}
				auto header = static_cast<ACE_HEADER *>(raw);
				if (header->AceType != ACCESS_ALLOWED_ACE_TYPE ||
					(header->AceFlags & INHERITED_ACE))
				{
					valid = false;
					break;
				}
				auto ace = static_cast<ACCESS_ALLOWED_ACE *>(raw);
				auto sid = reinterpret_cast<PSID>(&ace->SidStart);
				if (!IsValidSid(sid) ||
					(!EqualSid(sid, user.data()) && !EqualSid(sid, systemSid) &&
					 !EqualSid(sid, adminSid)))
					valid = false;
			}
			LocalFree(descriptor);
			if (!valid)
				error = "IPC directory is not protected for the current user";
			return valid;
		}
	};
	#else
	using NativeSocket = int;
	constexpr NativeSocket InvalidSocket = -1;
	bool InitializeSockets(std::string &) { return true; }
	int SocketError() { return errno; }
	bool SocketRetry(int code) { return code == EINTR || code == EAGAIN || code == EWOULDBLOCK; }
	void CloseSocket(NativeSocket socket) { close(socket); }
	std::string SocketErrorText(int code) { return strerror(code); }
	#endif

	class LocalUnixServer
	{
		using Clock = std::chrono::steady_clock;
		using Deadline = Clock::time_point;

		ProfileLock Lock;
		NativeSocket Listener = InvalidSocket;
		std::string Path;
		std::string Endpoint;
		std::atomic<bool> Stopping{false};
		std::thread Worker;
		std::mutex QueueMutex;
		std::deque<ScribeIpc::Request> Queue;
		static constexpr size_t MaxPending = 64;

		static bool Configure(NativeSocket fd, std::string &error)
		{
			#if WINNATIVE
			u_long nonblocking = 1;
			if (ioctlsocket(fd, FIONBIO, &nonblocking) != 0 ||
				!SetHandleInformation(reinterpret_cast<HANDLE>(fd), HANDLE_FLAG_INHERIT, 0))
			{
				error = "Unable to configure local socket: " + SocketErrorText(SocketError());
				return false;
			}
			#else
			int flags = fcntl(fd, F_GETFL);
			if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
				fcntl(fd, F_SETFD, FD_CLOEXEC) < 0)
			{
				error = "Unable to configure local socket: " + std::string(strerror(errno));
				return false;
			}
			#ifdef SO_NOSIGPIPE
			int enabled = 1;
			if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) < 0)
			{
				error = "Unable to configure local socket: " + std::string(strerror(errno));
				return false;
			}
			#elif !defined(MSG_NOSIGNAL)
			error = "This platform cannot safely suppress socket SIGPIPE";
			return false;
			#endif
			#endif
			return true;
		}

		static bool Wait(NativeSocket fd, short events, Deadline deadline, const std::atomic<bool> *stopping)
		{
			while (!stopping || !stopping->load())
			{
				auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
				if (left <= 0)
					return false;
				#if WINNATIVE
				WSAPOLLFD item = {fd, events, 0};
				int result = WSAPoll(&item, 1, static_cast<int>(std::min<int64_t>(left, 100)));
				#else
				struct pollfd item = {fd, events, 0};
				int result = poll(&item, 1, static_cast<int>(std::min<int64_t>(left, 100)));
				#endif
				if (result > 0)
					return (item.revents & events) != 0;
				if (result < 0 && !SocketRetry(SocketError()))
					return false;
			}
			return false;
		}

		static bool ReadAll(NativeSocket fd, uint8_t *data, size_t length, Deadline deadline,
							const std::atomic<bool> *stopping)
		{
			while (length)
			{
				if (!Wait(fd, POLLIN, deadline, stopping))
					return false;
				auto n = recv(fd, reinterpret_cast<char *>(data), static_cast<int>(length), 0);
				if (n > 0)
				{
					data += n;
					length -= n;
				}
				else if (n == 0 || !SocketRetry(SocketError()))
					return false;
			}
			return true;
		}

		static bool WriteAll(NativeSocket fd, const uint8_t *data, size_t length, Deadline deadline,
							 const std::atomic<bool> *stopping, size_t &written)
		{
			written = 0;
			while (written < length)
			{
				if (!Wait(fd, POLLOUT, deadline, stopping))
					return false;
				#ifdef MSG_NOSIGNAL
				auto n = send(fd, reinterpret_cast<const char *>(data + written), static_cast<int>(length - written), MSG_NOSIGNAL);
				#else
				auto n = send(fd, reinterpret_cast<const char *>(data + written), static_cast<int>(length - written), 0);
				#endif
				if (n > 0)
					written += n;
				else if (n == 0 || !SocketRetry(SocketError()))
					return false;
			}
			return true;
		}

		static bool Address(const std::string &path, sockaddr_un &address, std::string &error)
		{
			if (path.empty() || path.find('\0') != std::string::npos ||
				path.size() >= sizeof(address.sun_path))
			{
				error = "Local socket path is invalid or too long";
				return false;
			}
			address = {};
			address.sun_family = AF_UNIX;
			memcpy(address.sun_path, path.c_str(), path.size() + 1);
			#if defined(__APPLE__) || defined(__HAIKU__) || defined(HAIKU)
			address.sun_len = static_cast<uint8_t>(offsetof(sockaddr_un, sun_path) + path.size() + 1);
			#endif
			return true;
		}

		static socklen_t AddressLength(const sockaddr_un &address)
		{
			return static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + strlen(address.sun_path) + 1);
		}

		enum class DirectoryStatus { Valid, Missing, Error };

		static DirectoryStatus CheckDirectory(const std::string &path, std::string &error)
		{
			auto slash = path.find_last_of('/');
			if (slash == std::string::npos || slash == 0)
			{
				error = "Socket must be in a private directory";
				return DirectoryStatus::Error;
			}
			auto directory = path.substr(0, slash);
			struct stat info;
			if (lstat(directory.c_str(), &info) < 0)
			{
				auto code = errno;
				error = "Unable to inspect socket directory: " + std::string(strerror(code));
				return code == ENOENT ? DirectoryStatus::Missing : DirectoryStatus::Error;
			}
			if (!S_ISDIR(info.st_mode) || info.st_uid != geteuid() ||
				(info.st_mode & 0777) != 0700)
			{
				error = "Socket directory must be private and owned by this user";
				return DirectoryStatus::Error;
			}
			if (!PrivateParentPath(path, error))
				return DirectoryStatus::Error;
			return DirectoryStatus::Valid;
		}

		void Receive(int fd)
		{
			auto deadline = Clock::now() + std::chrono::seconds(5);
			ScribeIpc::Request::LFrame frame;
			if (!frame.Length(RequestHeaderSize))
			{
				LgiTrace("IPC request frame allocation failed\n");
				return;
			}
			if (!ReadAll(fd, frame.AddressOf(), frame.Length(), deadline, &Stopping))
				return;
			size_t offset = sizeof(RequestMagic);
			uint32_t length;
			uint8_t response = 'I';
			if (memcmp(frame.AddressOf(), RequestMagic, sizeof(RequestMagic)) == 0 &&
				ReadUInt32(frame, offset, length) &&
				length <= ScribeIpc::MaxRequestSize - RequestHeaderSize)
			{
				if (!frame.Length(RequestHeaderSize + length))
				{
					LgiTrace("IPC request frame allocation failed\n");
					return;
				}
				if (!ReadAll(fd, frame.AddressOf() + RequestHeaderSize, length, deadline, &Stopping))
					return;
				ScribeIpc::Request request;
				LError error;
				if (request.Serialize(frame, error, false))
				{
					std::lock_guard<std::mutex> guard(QueueMutex);
					if (Queue.size() < MaxPending)
					{
						Queue.emplace_back();
						Queue.back().Swap(request);
						response = 'A';
					}
					else
						response = 'B';
				}
			}
			size_t written;
			WriteAll(fd, &response, 1, deadline, &Stopping, written);
		}

		void Run()
		{
			while (!Stopping.load())
			{
				if (!Wait(Listener, POLLIN, Clock::now() + std::chrono::milliseconds(200), &Stopping))
					continue;
				int client = accept(Listener, nullptr, nullptr);
				if (client < 0)
				{
					if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
						LgiTrace("IPC accept failed: %s\n", strerror(errno));
					continue;
				}
				std::string error;
				if (Configure(client, error))
					Receive(client);
				else
					LgiTrace("IPC client setup failed: %s\n", error.c_str());
				close(client);
			}
		}

	public:
		enum class StartResult { Listening, Busy, Error };
		enum class SendResult { Accepted, Rejected, NotConnected, Unknown, Error };

		LocalUnixServer() = default;
		~LocalUnixServer() { Stop(); }
		LocalUnixServer(const LocalUnixServer &) = delete;
		LocalUnixServer &operator=(const LocalUnixServer &) = delete;

		StartResult Start(const std::string &lockPath, const std::string &directory, std::string &error)
		{
			error.clear();
			if (Listener >= 0)
			{
				error = "Local socket is already listening";
				return StartResult::Error;
			}
			Endpoint.clear();
			auto lockResult = Lock.Acquire(lockPath, error);
			if (lockResult == ProfileLock::Result::Error)
				return StartResult::Error;
			if (directory.empty() || directory.back() == '/')
			{
				error = "Invalid socket directory";
				Lock.Release();
				return StartResult::Error;
			}
			Endpoint = directory + "/" + Lock.GetIdentity();
			if (lockResult == ProfileLock::Result::Busy)
				return StartResult::Busy;
			auto fail = [this]() { Stop(); return StartResult::Error; };
			const auto &path = Endpoint;
			sockaddr_un address;
			if (!Address(path, address, error))
				return fail();
			if (CheckDirectory(path, error) != DirectoryStatus::Valid)
				return fail();
			struct stat info;
			if (lstat(path.c_str(), &info) == 0)
			{
				if (!S_ISSOCK(info.st_mode) || info.st_uid != geteuid() || unlink(path.c_str()) < 0)
				{
					error = "Unable to remove stale local socket safely";
					return fail();
				}
			}
			else if (errno != ENOENT)
			{
				error = "Unable to inspect local socket: " + std::string(strerror(errno));
				return fail();
			}
			Listener = socket(AF_UNIX, SOCK_STREAM, 0);
			if (Listener < 0)
			{
				error = "Unable to create local socket: " + std::string(strerror(errno));
				return fail();
			}
			if (!Configure(Listener, error))
				return fail();
			if (bind(Listener, reinterpret_cast<sockaddr *>(&address), AddressLength(address)) < 0)
			{
				error = "Unable to bind local socket: " + std::string(strerror(errno));
				return fail();
			}
			Path = path;
			if (chmod(path.c_str(), 0600) < 0 || listen(Listener, 32) < 0)
			{
				error = "Unable to listen on local socket: " + std::string(strerror(errno));
				return fail();
			}
			Stopping = false;
			try
			{
				Worker = std::thread(&LocalUnixServer::Run, this);
			}
			catch (const std::system_error &e)
			{
				error = "Unable to start local socket worker: " + std::string(e.what());
				return fail();
			}
			return StartResult::Listening;
		}

		const std::string &EndpointPath() const { return Endpoint; }

		void StopListening()
		{
			Stopping = true;
			if (Worker.joinable())
				Worker.join();
			if (Listener >= 0)
			{
				close(Listener);
				Listener = -1;
			}
			if (!Path.empty())
			{
				if (unlink(Path.c_str()) < 0 && errno != ENOENT)
					LgiTrace("IPC socket cleanup failed: %s\n", strerror(errno));
				Path.clear();
			}
		}

		void Stop()
		{
			StopListening();
			Lock.Release();
			std::lock_guard<std::mutex> guard(QueueMutex);
			Queue.clear();
		}

		bool Pop(ScribeIpc::Request &request)
		{
			std::lock_guard<std::mutex> guard(QueueMutex);
			if (Queue.empty())
				return false;
			request.Swap(Queue.front());
			Queue.pop_front();
			return true;
		}

		static SendResult Send(const std::string &path, ScribeIpc::Request &request,
							   std::string &error)
		{
			error.clear();
			ScribeIpc::Request::LFrame frame;
			sockaddr_un address;
			LError codecError;
			if (!request.Serialize(frame, codecError, true))
			{
				error = codecError.GetMsg().Get();
				return SendResult::Error;
			}
			if (!Address(path, address, error))
				return SendResult::Error;
			auto directoryStatus = CheckDirectory(path, error);
			if (directoryStatus != DirectoryStatus::Valid)
				return directoryStatus == DirectoryStatus::Missing ? SendResult::NotConnected : SendResult::Error;
			struct stat info;
			if (lstat(path.c_str(), &info) < 0)
			{
				auto code = errno;
				error = "Unable to inspect local socket: " + std::string(strerror(code));
				return code == ENOENT ? SendResult::NotConnected : SendResult::Error;
			}
			if (!S_ISSOCK(info.st_mode) || info.st_uid != geteuid())
			{
				error = "Local socket is not owned by this user";
				return SendResult::Error;
			}
			int fd = socket(AF_UNIX, SOCK_STREAM, 0);
			if (fd < 0)
			{
				error = "Unable to create local socket: " + std::string(strerror(errno));
				return SendResult::Error;
			}
			if (!Configure(fd, error))
			{
				close(fd);
				return SendResult::Error;
			}
			auto deadline = Clock::now() + std::chrono::seconds(5);
			if (connect(fd, reinterpret_cast<sockaddr *>(&address), AddressLength(address)) < 0)
			{
				int code = errno;
				if (code == EINPROGRESS && Wait(fd, POLLOUT, deadline, nullptr))
				{
					socklen_t size = sizeof(code);
					if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &code, &size) < 0)
						code = errno;
				}
				if (code)
				{
					error = "Unable to connect to local socket: " + std::string(strerror(code));
					close(fd);
					return SendResult::NotConnected;
				}
			}
			size_t written;
			if (!WriteAll(fd, frame.AddressOf(), frame.Length(), deadline, nullptr, written))
			{
				error = written ? "Request delivery outcome is unknown" : "Unable to send request";
				close(fd);
				return written ? SendResult::Unknown : SendResult::Error;
			}
			uint8_t response;
			if (!ReadAll(fd, &response, 1, deadline, nullptr))
			{
				error = "Request delivery outcome is unknown";
				close(fd);
				return SendResult::Unknown;
			}
			close(fd);
			if (response == 'A')
				return SendResult::Accepted;
			if (response == 'B')
				error = "Primary request queue is full";
			else if (response == 'I')
				error = "Primary rejected invalid request";
			else
			{
				error = "Request delivery outcome is unknown: invalid response";
				return SendResult::Unknown;
			}
			return SendResult::Rejected;
		}
	};
}

#ifdef _DEBUG
bool ScribeIpc::TestUnixTransport()
{
	char *resolved = realpath("/tmp", nullptr);
	if (!resolved)
		return false;
	std::string pattern = std::string(resolved) + "/scribe-ipc-test-XXXXXX";
	free(resolved);
	std::vector<char> directory(pattern.begin(), pattern.end());
	directory.push_back(0);
	if (!mkdtemp(directory.data()))
		return false;

	struct Cleanup
	{
		std::string Directory;
		std::string Socket;
		~Cleanup()
		{
			if (!Socket.empty())
				unlink(Socket.c_str());
			unlink((Directory + "/lock").c_str());
			unlink((Directory + "/other-lock").c_str());
			rmdir(Directory.c_str());
		}
	} cleanup = {directory.data(), ""};
	auto lockPath = cleanup.Directory + "/lock";
	std::string error;
	LocalUnixServer server;
	if (server.Start(lockPath, cleanup.Directory, error) != LocalUnixServer::StartResult::Listening)
		return false;
	auto socketPath = cleanup.Socket = server.EndpointPath();
	{
		LocalUnixServer second;
		if (second.Start(lockPath, cleanup.Directory, error) != LocalUnixServer::StartResult::Busy ||
			second.EndpointPath() != socketPath)
			return false;
	}

	Request input, output;
	input.WorkingDirectory = "/tmp";
	for (auto arg : {"", "-s", "\"test\"", "\xe2\x98\x83"})
		input.Arguments.New() = arg;
	input.Arguments.New() = LString("z") * 4096;
	if (LocalUnixServer::Send(socketPath, input, error) != LocalUnixServer::SendResult::Accepted ||
		!server.Pop(output) ||
		output.WorkingDirectory != input.WorkingDirectory || output.Arguments != input.Arguments ||
		server.Pop(output))
		return false;

	input.Arguments.Length(0);
	{
		LocalUnixServer other;
		if (other.Start(cleanup.Directory + "/other-lock", cleanup.Directory, error) !=
				LocalUnixServer::StartResult::Listening ||
			other.EndpointPath() == socketPath ||
			LocalUnixServer::Send(other.EndpointPath(), input, error) != LocalUnixServer::SendResult::Accepted ||
			!other.Pop(output))
			return false;
	}
	for (int i = 0; i < 64; i++)
	{
		if (LocalUnixServer::Send(socketPath, input, error) != LocalUnixServer::SendResult::Accepted)
			return false;
	}
	if (LocalUnixServer::Send(socketPath, input, error) != LocalUnixServer::SendResult::Rejected ||
		error.empty())
		return false;
	for (int i = 0; i < 64; i++)
	{
		if (!server.Pop(output))
			return false;
	}
	server.StopListening();
	{
		LocalUnixServer second;
		if (second.Start(lockPath, cleanup.Directory, error) != LocalUnixServer::StartResult::Busy)
			return false;
	}
	server.Stop();
	int fake = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fake < 0)
		return false;
	sockaddr_un address = {};
	address.sun_family = AF_UNIX;
	if (socketPath.size() >= sizeof(address.sun_path))
	{
		close(fake);
		return false;
	}
	memcpy(address.sun_path, socketPath.c_str(), socketPath.size() + 1);
	auto addressLength = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + socketPath.size() + 1);
	#if defined(__APPLE__) || defined(__HAIKU__) || defined(HAIKU)
	address.sun_len = static_cast<uint8_t>(addressLength);
	#endif
	if (bind(fake, reinterpret_cast<sockaddr *>(&address), addressLength) < 0 || listen(fake, 1) < 0)
	{
		close(fake);
		return false;
	}
	Request::LFrame frame;
	LError codecError;
	if (!input.Serialize(frame, codecError, true))
	{
		close(fake);
		return false;
	}
	std::atomic<bool> receivedRequest{false};
	std::thread noAck;
	try
	{
		noAck = std::thread([fake, expected = frame.Length(), &receivedRequest]() mutable
		{
			struct pollfd item = {fake, POLLIN, 0};
			if (poll(&item, 1, 5000) > 0)
			{
				int client = accept(fake, nullptr, nullptr);
				if (client >= 0)
				{
					struct timeval timeout = {5, 0};
					if (setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0)
					{
						char buffer[1024];
						while (expected)
						{
							auto received = recv(client, buffer, std::min(expected, sizeof(buffer)), 0);
							if (received <= 0)
								break;
							expected -= received;
						}
						receivedRequest = expected == 0;
					}
					close(client);
				}
			}
		});
	}
	catch (const std::system_error &)
	{
		close(fake);
		return false;
	}
	auto result = LocalUnixServer::Send(socketPath, input, error);
	noAck.join();
	close(fake);
	if (result != LocalUnixServer::SendResult::Unknown || error.empty() || !receivedRequest ||
		unlink(socketPath.c_str()) < 0)
		return false;
	if (server.Start(lockPath, cleanup.Directory, error) != LocalUnixServer::StartResult::Listening ||
		server.EndpointPath() != socketPath ||
		server.Pop(output) ||
		LocalUnixServer::Send(socketPath, input, error) != LocalUnixServer::SendResult::Accepted)
		return false;
	return server.Pop(output);
}
#endif
#endif

#if 0
#define TRACE(...) LgiTrace(__VA_ARGS__)
#else
#define TRACE(...)
#endif

////////////////////////////////////////////////////////////////////////////////////
// This is a shared memory block format for instances of Scribe to sort out who is
// doing what.
#define SCRIBE_INSTANCE_MAGIC		0x33448080		// Scribe record
#define MUL_INSTANCE_MAGIC			0x334480FF		// Multi-user login record
#define SCRIBE_INSTANCE_MAX			8

#define SCRIBE_IPC_LONG_ARGS		0x00000001		// Args is longer than 256 bytes
// This is first segment.
#define SCRIBE_IPC_CONTINUE_ARGS	0x00000002		// Continue with next segment of
// long args.
#undef _Reserved_
class ScribeIpcInstance
{
public:
	uint32_t Magic;
	OsProcessId Pid;
	uint32_t WindowHandle;
	char OptionsPath[256];
	char Args[256];
	char Password[32];
	uint32_t Flags;
	uchar _Reserved_[92];

	bool Valid()
	{
		return
			#ifndef __llvm__
			this != 0 &&
			#endif
			(Magic == SCRIBE_INSTANCE_MAGIC || Magic == MUL_INSTANCE_MAGIC);
	}

	bool IsMul()
	{
		return Valid() && Magic == MUL_INSTANCE_MAGIC;
	}

	bool IsScribe()
	{
		return Valid() && Magic == SCRIBE_INSTANCE_MAGIC;
	}

	void Clear()
	{
		memset(this, 0, sizeof(ScribeIpcInstance));
	}
};

LString GetUtfArgs()
{
	auto Args = LAppInst->GetAppArgs();

	#if WINNATIVE
		LAutoString u(WideToUtf8(Args->GetFull()));
		return LString(u.Get());
	#elif defined(LINUX)
		std::vector<std::string> args;
		for (int i = 1; i < Args->Args; i++)
			args.emplace_back(Args->Arg[i]);
		auto encoded = ScribeIpcArgs::Encode(args);
		return LString(encoded.c_str());
	#else
		LStringPipe p;
		for (int i=1; i<Args->Args; i++)
		{
			if (i > 1) p.Push(" ");
			char *Sp = strchr(Args->Arg[i], ' ');
			if (Sp) p.Push("\"");
			p.Push(Args->Arg[i]);
			if (Sp) p.Push("\"");
		}
		return p.NewLStr();
	#endif
}

struct ScribeIpcPriv
{
	bool onLoadCalled = false;

	virtual ~ScribeIpcPriv() {}

	virtual void OnLoad(const char *FileName, LString *MulPassword, std::function<void(bool)> Callback) = 0;
	virtual bool AddProfile(const char *, std::string &error)
	{
		error = "The current IPC transport cannot lock a second profile";
		return false;
	}
	virtual void StopListening() {}
	virtual bool OnPulse(std::function<void()> Dispatch) = 0;
};

#if !WINNATIVE
struct UnixIpc : public ScribeIpcPriv
{
	LView *View;
	LocalUnixServer Server;
	std::vector<std::unique_ptr<LocalUnixServer>> AdditionalServers;
	std::string ProfilePath;
	std::string Directory;

	explicit UnixIpc(LView *view) : View(view) {}

	static bool CanonicalOptionsPath(const char *file, std::string &path, std::string &error)
	{
		if (!file || !*file)
		{
			error = "No options file was selected";
			return false;
		}
		char *resolved = realpath(file, nullptr);
		if (resolved)
		{
			path = resolved;
			free(resolved);
			return true;
		}
		auto code = errno;
		struct stat info;
		if (code != ENOENT || lstat(file, &info) == 0 || errno != ENOENT)
		{
			error = "Unable to resolve options file: " + std::string(strerror(code));
			return false;
		}
		std::string input(file);
		auto slash = input.find_last_of('/');
		auto parent = slash == std::string::npos ? "." :
					  slash == 0 ? "/" : input.substr(0, slash);
		auto leaf = slash == std::string::npos ? input : input.substr(slash + 1);
		if (leaf.empty() || leaf == "." || leaf == "..")
		{
			error = "Invalid options filename";
			return false;
		}
		resolved = realpath(parent.c_str(), nullptr);
		if (!resolved)
		{
			error = "Unable to resolve options directory: " + std::string(strerror(errno));
			return false;
		}
		path = resolved;
		free(resolved);
		if (path != "/")
			path += '/';
		path += leaf;
		return true;
	}

	static bool RuntimeDirectory(std::string &directory, std::string &error)
	{
		char *temp = realpath("/tmp", nullptr);
		if (!temp)
		{
			error = "Unable to resolve the temporary directory: " + std::string(strerror(errno));
			return false;
		}
		directory = std::string(temp) + "/scribe-ipc-" + std::to_string(geteuid());
		free(temp);
		if (mkdir(directory.c_str(), 0700) < 0 && errno != EEXIST)
		{
			error = "Unable to create the IPC directory: " + std::string(strerror(errno));
			return false;
		}
		struct stat info;
		if (lstat(directory.c_str(), &info) < 0 || !S_ISDIR(info.st_mode) ||
			info.st_uid != geteuid() || (info.st_mode & 0777) != 0700 ||
			!PrivateParentPath(directory + "/socket", error))
		{
			if (error.empty())
				error = "IPC directory is not private or is not owned by this user";
			return false;
		}
		return true;
	}

	static bool CaptureRequest(ScribeIpc::Request &request, std::string &error)
	{
		std::vector<char> cwd(256);
		while (!getcwd(cwd.data(), cwd.size()))
		{
			if (errno != ERANGE || cwd.size() >= ScribeIpc::MaxRequestSize / 2)
			{
				error = "Unable to determine the working directory: " + std::string(strerror(errno));
				return false;
			}
			cwd.resize(cwd.size() * 2);
		}
		request.WorkingDirectory = cwd.data();
		auto args = LAppInst->GetAppArgs();
		if (!args || args->Args < 1 || !args->Arg)
		{
			error = "Unable to read application arguments";
			return false;
		}
		for (int i = 1; i < args->Args; ++i)
		{
			if (!args->Arg[i])
			{
				error = "Invalid application argument";
				return false;
			}
			request.Arguments.New() = args->Arg[i];
		}
		return true;
	}

	void OnLoad(const char *file, LString *, std::function<void(bool)> callback) override
	{
		std::string error, optionsPath, directory;
		ScribeIpc::Request request;
		if (CanonicalOptionsPath(file, optionsPath, error) &&
			RuntimeDirectory(directory, error) &&
			CaptureRequest(request, error))
		{
			auto lockPath = optionsPath + ".lock";
			auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			for (;;)
			{
				auto state = Server.Start(lockPath, directory, error);
				if (state == LocalUnixServer::StartResult::Listening)
				{
					ProfilePath = optionsPath;
					Directory = directory;
					callback(true);
					return;
				}
				if (state == LocalUnixServer::StartResult::Error)
					break;
				auto result = LocalUnixServer::Send(Server.EndpointPath(), request, error);
				if (result == LocalUnixServer::SendResult::Accepted)
				{
					callback(false);
					return;
				}
				if (result != LocalUnixServer::SendResult::NotConnected)
					break;
				if (std::chrono::steady_clock::now() >= deadline)
				{
					error = "The running Scribe instance did not start its IPC endpoint in time";
					break;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
			}
		}
		LgiTrace("Scribe IPC error: %s\n", error.c_str());
		LgiMsg(View, "Unable to start or forward to Scribe: %s", AppName, MB_OK, error.c_str());
		callback(false);
	}

	bool AddProfile(const char *file, std::string &error) override
	{
		std::string optionsPath;
		if (!CanonicalOptionsPath(file, optionsPath, error))
			return false;
		if (optionsPath == ProfilePath)
		{
			error = "The migration destination is the current profile";
			return false;
		}
		std::unique_ptr<LocalUnixServer> server(new LocalUnixServer);
		auto result = server->Start(optionsPath + ".lock", Directory, error);
		if (result != LocalUnixServer::StartResult::Listening)
		{
			if (result == LocalUnixServer::StartResult::Busy)
				error = "The migration destination is already in use";
			return false;
		}
		AdditionalServers.push_back(std::move(server));
		return true;
	}

	bool OnPulse(std::function<void()>) override
	{
		auto wnd = dynamic_cast<ScribeWnd *>(View);
		if (!wnd)
		{
			LgiTrace("Scribe IPC receiver has no Scribe window\n");
			return false;
		}
		ScribeIpc::Request request;
		while (Server.Pop(request))
			wnd->OnIpcRequest(request);
		for (auto &server : AdditionalServers)
			while (server->Pop(request))
				wnd->OnIpcRequest(request);
		return false;
	}

	void StopListening() override
	{
		Server.StopListening();
		for (auto &server : AdditionalServers)
			server->StopListening();
	}
};
#endif

struct SocketIpc :
	public ScribeIpcPriv,
	public LThread,
	public LCancel
{
	struct Connection : public LSocket
	{
		bool connecting = false;
		uint64_t connectTs = 0;
		LString output;
		LArray<char> input;
		std::function<void(bool)> callback;
	};

	#define SECONDS(s)						  ((s)*1000)
	constexpr static int IPC_PORT 			  = 4455;
	constexpr static int CONNECT_TIMEOUT      = SECONDS(2); // This is localhost... should be quick
	constexpr static int LISTEN_RETRY         = SECONDS(30);
	constexpr static const char *OptPid       = "Pid";
	constexpr static const char *OptArgs      = "Args";
	constexpr static const char *OptStatus    = "Status";
	constexpr static const char *OptProcessed = "Processed";
	constexpr static const char *OptIgnored   = "Ignored";

	LAutoPtr<LSocket> Listen;
	LArray<Connection*> Connections;
	LView *View = NULL;

	const char *GetClass() { return "SocketIpc"; }

	SocketIpc(LView *view) :
		LThread("SocketIpc"),
		View(view)
	{
		Run();
	}

	~SocketIpc()
	{
		Cancel();
		WaitForExit();
		Connections.DeleteObjects();
	}
	
	int Main()
	{
		const int WAIT = 5; // ms
		uint64_t ListenTs = 0;

		TRACE("%s main running...\n", GetClass());

		// While we're running...
		while (!IsCancelled())
		{
			// Check for incoming connections:
			if (Listen)
			{
				if (Listen->IsReadable(WAIT))
				{
					// TRACE("%s:%i - listen is readable\n", _FL);
					LAutoPtr<Connection> client(new Connection);
					if (Listen->Accept(client))
					{
						TRACE("%s:%i - got client\n", _FL);
						Connections.Add(client.Release());
					}
				}
			}
			else
			{
				// Keep trying to setup a listening socket:
				auto Now = LCurrentTime();
				if (Now - ListenTs >= LISTEN_RETRY)
				{
					// Setup a new listen socket:
					if (Listen.Reset(new LSocket))
					{
						if (!Listen->Listen(IPC_PORT))
						{
							TRACE("%s:%i - Listen on %i failed.\n", _FL, IPC_PORT);
							Listen.Reset();
						}
						else
						{
							TRACE("%s:%i - Listen on %i success!\n", _FL, IPC_PORT);
						}
					}
					ListenTs = Now;
				}
			}
			
			// Process the existing connections:
			LArray<Connection*> dead;
			for (auto c: Connections)
			{
				if (c->connecting)
				{
					// For sockets that still need to connect:
					if (c->Open("localhost", IPC_PORT))
					{
						TRACE("%s:%i - outgoing connection success.\n", _FL);
						c->connecting = false;
					}
					else
					{
						if (c->connectTs)
						{
							if (LCurrentTime() - c->connectTs > CONNECT_TIMEOUT)
							{
								TRACE("%s:%i - outgoing connection time out.\n", _FL);
								dead.Add(c);
								
								// Run the callback in the GUI thread:
								RunConnectionCallback(	c,
														// args were not passed successfully to another instance:
														true);
							}
						}
						else
						{
							c->connectTs = LCurrentTime();
							// TRACE("%s:%i - outgoing connection failed.\n", _FL);
						}
					}
				}
				else if (c->output)
				{
					// There is some data to write first:
					if (c->IsWritable(WAIT))
					{
						auto wr = c->Write(c->output.Get(), c->output.Length());
						// TRACE("%s:%i - Wrote %i to socket\n", _FL, (int)wr);
						if (wr != c->output.Length())
							dead.Add(c);
						else
							c->output.Empty();
					}
					else
					{
						TRACE("%s:%i - not writeable.\n", _FL);
					}
				}
				else if (c->IsReadable(WAIT))
				{
					// Check for incoming data:
					char buf[256];
					auto rd = c->Read(buf, sizeof(buf));
					// TRACE("%s:%i - got %i bytes for connection\n", _FL, (int)rd);
					if (rd > 0)
					{
						c->input.Add(buf, rd);
						OnData(c);
					}
					else dead.Add(c);
				}
			}
			
			// Clean up the finished connections:
			for (auto d: dead)
			{
				TRACE("%s:%i - deleting dead connection\n", _FL);
				Connections.Delete(d);
				DeleteObj(d);
			}
		}
		
		return 0;
	}

	void OnArgs(LString Args)
	{
		TRACE("%s:%i - OnArgs: %s\n", _FL, Args.Get());
		auto result = View->RunCallback<int>(_FL,
			[this, Args]()
			{
				OsAppArguments AppArgs(0, 0);
				AppArgs.Set(LString(AppName) + " " + Args);
				LAppInst->SetAppArgs(AppArgs);
				
				auto Wnd = dynamic_cast<ScribeWnd*>(View);
				if (Wnd)
					Wnd->OnCommandLine();
				else
					TRACE("%s:%i - View is not ScribeWnd?\n", _FL);

				return 1;
			},
			5000, // no idea what this should be...?
			this);
	}
	
	void RunConnectionCallback(Connection *c, bool status)
	{
		if (c->callback)
		{
			if (!View)
			{
				TRACE("%s:%i - RunConnectionCallback: param err %i %i\n", _FL, c->callback != NULL, View != NULL);
				return;
			}

			#if LGI_VIEW_HANDLE
			// Wait for a handle, otherwise post event will fail...
			auto Start = LCurrentTime();
			while (!View->Handle())
			{
				LSleep(10);
				if (LCurrentTime() - Start > 5000)
				{
					LAssert(!"No handle!");
					return;
				}
			}
			#endif

			// Run the callback in the GUI thread and wait for it to complete...
			auto result = View->RunCallback<int>(_FL,
				[this, callback = c->callback, status]()
				{
					callback(status);
					return 1;
				},
				5000, // no idea what this should be...?
				this);

			LAssert(result);
		}
	}

	void OnData(Connection *c)
	{
		auto ptr = c->input.AddressOf();
		if (!ptr)
			return;

		auto endOfFile = Strnstr(ptr, "\n\n", c->input.Length());
		if (!endOfFile)
			return;

		// Data complete...
		int64 RemotePid = -1;
		LString Args;
		auto lines = LString(ptr, endOfFile-ptr).SplitDelimit("\n");
		for (auto ln: lines)
		{
			auto v = ln.SplitDelimit(":", 1);
			if (v.Length() == 2)
			{
				if (v[0].Equals(OptPid))
				{
					RemotePid = v[1].Int();
				}
				else if (v[0].Equals(OptArgs))
				{
					Args = v[1];
				}
				else if (v[0].Equals(OptStatus))
				{
					auto &response = v[1];
					auto status = !response.Equals(OptProcessed);
					TRACE("%s:%i - remote status: %i\n", _FL, status);
					if (c->callback)
						RunConnectionCallback(c, status);

					Connections.Delete(c);
					DeleteObj(c);
					return;
				}
			}
		}

		if (RemotePid >= 0)
		{
			bool status = LProcessId() != RemotePid && Args.Length() > 0;
			LString response;
			response.Printf("%s:%s\n\n", OptStatus, status ? OptProcessed : OptIgnored);
			
			auto wr = c->Write(response.Get(), response.Length());
			TRACE("%s:%i - Wrote %i status bytes.\n", _FL, (int)wr);
			Connections.Delete(c);
			DeleteObj(c);
			if (status)
				OnArgs(Args);
		}
	}

	void OnLoad(const char *FileName, LString *MulPassword, std::function<void(bool)> Callback)
	{
		TRACE("%s:%i - OnLoad=%s\n", _FL, FileName);

		// Try and send data to running inst:
		LAutoPtr<Connection> s(new Connection);
		if (s)
		{
			s->IsBlocking(false);
			s->callback = Callback;
			s->connecting = true;
			s->output.Printf("%s:%u\n"
							"%s:%s\n"
							"\n",
							OptPid, LProcessId(),
							OptArgs, GetUtfArgs().Get());

			auto connected = s->Open("localhost", IPC_PORT);
			TRACE("%s:%i - connected=%i\n", _FL, connected);
			if (connected)
				s->connecting = false;
			TRACE("%s:%i - outbound connection: %i\n", _FL, connected);
			Connections.Add(s.Release());
			return;
		}
		
		if (Callback)
			Callback(true);
	}

	bool OnPulse(std::function<void()> Dispatch)
	{
		return false;
	}
};

struct SharedMemIpc : public ScribeIpcPriv
{
	// Shared memory impl:
	LAutoPtr<LSharedMemory>	Mem;
	ScribeIpcInstance *ThisInst = NULL;
	ScribeIpcInstance *Mul = NULL;
	LView *View = NULL;

	SharedMemIpc(LView *view) : View(view)
	{
		#ifdef HAIKU

		#else

			if (Mem.Reset(new LSharedMemory("Scribe", SCRIBE_INSTANCE_MAX * sizeof(ScribeIpcInstance)))
				&&
				Mem->GetPtr())
			{
				ScribeIpcInstance *InstLst = (ScribeIpcInstance*) Mem->GetPtr();
				for (int i=0; i<SCRIBE_INSTANCE_MAX; i++)
				{
					if (InstLst[i].Valid())
					{
						if (!LIsProcess(InstLst[i].Pid))
						{
							TRACE("Crashed instance %i\n", InstLst[i].Pid);
							InstLst[i].Clear();
						}
					}
					else if (!ThisInst)
					{
						// Use free slot for this instance:
						ThisInst = InstLst + i;
						memset(ThisInst, 0, sizeof(ScribeIpcInstance));
						ThisInst->Pid = LProcessId();
						ThisInst->Magic = SCRIBE_INSTANCE_MAGIC; // Do this last
					}
				}
			}
			else Mem.Reset();

		#endif
	}

	~SharedMemIpc()
	{
		Close();
	}

	void Close()
	{
		// Remove our instance from the shared memory
		if (Mem && Mem->GetPtr())
		{
			auto InstLst = (ScribeIpcInstance*) Mem->GetPtr();

			if (ThisInst)
				memset(ThisInst, 0, sizeof(*ThisInst));

			int c = 0;
			for (int i=0; i<SCRIBE_INSTANCE_MAX; i++)
			{
				if (InstLst[i].Valid())
					c++;
			}

			if (!c)
				Mem->Destroy();
		}	

		ThisInst = NULL;
		Mem.Reset();
	}

	ScribeIpcInstance *FindRunningInstance(const char *FileName, LString *MulPassword)
	{
		if (!Mem)
			return NULL;

		auto InstLst = (ScribeIpcInstance*) Mem->GetPtr();

		for (int i=0; i<SCRIBE_INSTANCE_MAX; i++)
		{
			if (InstLst[i].IsMul())
			{
				Mul = InstLst + i;
				if (MulPassword)
					*MulPassword = Mul->Password;
				break;
			}
		}

		for (int i=0; i<SCRIBE_INSTANCE_MAX; i++)
		{
			if (InstLst[i].IsScribe() && (InstLst+i) != ThisInst)
			{
				if (Mul || _stricmp(InstLst[i].OptionsPath, FileName) == 0)
				{
					int Pid = InstLst[i].Pid;
					if (!LIsProcess(Pid))
					{
						// Not a valid process... it died?
						continue;
					}

					return InstLst + i;
				}
			}
		}

		return NULL;
	}

	bool SendArgs(ScribeIpcInstance *RunningInst)
	{
		auto Utf8 = GetUtfArgs();
		if (!Utf8)
			return false;

		if (Utf8.Length() > 255)
		{
			RunningInst->Flags |= SCRIBE_IPC_LONG_ARGS;
			RunningInst->Flags &= ~SCRIBE_IPC_CONTINUE_ARGS;
			auto Len = Utf8.Length();
			for (char *u = Utf8.Get(); Len > 0; u += 255)
			{
				ssize_t Part = MIN(sizeof(RunningInst->Args)-1, Len);

				memcpy(RunningInst->Args, u, Part);
				Len -= Part;

				int64 Start = LCurrentTime();
				while (LCurrentTime() - Start < 60000)
				{
					if (TestFlag(RunningInst->Flags, SCRIBE_IPC_CONTINUE_ARGS) &&
						RunningInst->Args[0] == 0)
					{
						Start = 0;
						break;
					}
					LSleep(10);
				}
				if (Start)
				{
					TRACE("%s:%i - SendLA timed out.\n", _FL);
					break;
				}
			}

			RunningInst->Flags &= ~(SCRIBE_IPC_CONTINUE_ARGS | SCRIBE_IPC_LONG_ARGS);
		}
		else
		{
			strcpy_s(RunningInst->Args, sizeof(RunningInst->Args), Utf8);
		}

		return true;
	}

	void OnLoad(const char *FileName, LString *MulPassword, std::function<void(bool)> Callback)
	{
		// Search for other instances of Scribe
		auto RunningInst = FindRunningInstance(FileName, MulPassword);
		if (RunningInst)
		{
			if (SendArgs(RunningInst))
			{
				TRACE("Passed args to the other running instance of Scribe (pid=%i)\n", RunningInst->Pid);
				if (Callback)
					Callback(false);
				return;
			}

			if (Mul && LFileExists(Mul->OptionsPath))
			{
				// No instance of Scribe is running, but MUL may be keeping
				// the previously run instance around. So we should run that
				// by using the options file and password from MUL's instance
				// record.
				LAssert(!"Fixme");
				// d->Options.Reset(new LOptionsFile(Mul->OptionsPath));
			}
		}

		// Insert ourselves into the instance list
		if (ThisInst)
		{
			strcpy_s(ThisInst->OptionsPath, sizeof(ThisInst->OptionsPath), FileName);
		}

		if (Callback)
			Callback(true);
	}

	bool OnPulse(std::function<void()> Dispatch)
	{
		bool Result = false;

		if (ThisInst && ValidStr(ThisInst->Args))
		{
			LStringPipe p;
			p.Push(ThisInst->Args);
			if (ThisInst->Flags & SCRIBE_IPC_LONG_ARGS)
			{
				ThisInst->Flags |= SCRIBE_IPC_CONTINUE_ARGS;

				int64 Start = LCurrentTime();
				while (	TestFlag(ThisInst->Flags, SCRIBE_IPC_LONG_ARGS) &&
					LCurrentTime() - Start < 60000)
				{
					ZeroObj(ThisInst->Args);
					while (	TestFlag(ThisInst->Flags, SCRIBE_IPC_LONG_ARGS) &&
						!ThisInst->Args[0] &&
						LCurrentTime() - Start < 60000)
					{
						LSleep(10);
					}
					p.Push(ThisInst->Args);
				}
			}
			ZeroObj(ThisInst->Args);

			auto Args = p.NewLStr();
			if (Args)
			{
				TRACE("Received cmd line: %s\n", Args.Get());
				#ifdef LINUX
				auto original = LAppInst->GetAppArgs();
				OsAppArguments savedArgs(original->Args, original->Arg);
				std::string message(Args.Get(), Args.Length());
				if (ScribeIpcArgs::IsFramed(message))
				{
					std::vector<std::string> args;
					if (!ScribeIpcArgs::Decode(message, args))
					{
						LgiTrace("%s:%i - Invalid forwarded argument data.\n", _FL);
						return false;
					}
					std::vector<const char *> argv = {AppName};
					for (const auto &arg : args)
						argv.push_back(arg.c_str());
					OsAppArguments AppArgs(argv.size(), argv.data());
					LAppInst->SetAppArgs(AppArgs);
				}
				else
				#endif
				{
					OsAppArguments AppArgs(0, 0);
					AppArgs.Set(LString(AppName) + " " + Args);
					LAppInst->SetAppArgs(AppArgs);
				}

				if (LAppInst->GetOption("m") &&
					LAppInst->GetOption("f"))
					;
				else
					LAppInst->OnCommandLine();

				Dispatch();
				#ifdef LINUX
				LAppInst->SetAppArgs(savedArgs);
				#endif
				Result = true;
			}
		}

		return Result;
	}
};

ScribeIpc::ScribeIpc(LView *view)
{
	#if WINNATIVE
	d = new SharedMemIpc(view);
	#else
	d = new UnixIpc(view);
	#endif
}

ScribeIpc::~ScribeIpc()
{
	DeleteObj(d);
}

void ScribeIpc::OnLoad(const char *FileName, LString *MulPassword, std::function<void(bool)> Callback)
{
	if (d->onLoadCalled)
		return;

	d->onLoadCalled = true;
	d->OnLoad(FileName, MulPassword, Callback);
}

bool ScribeIpc::OnPulse(std::function<void()> Dispatch)
{
	return d->OnPulse(Dispatch);
}

bool ScribeIpc::AddProfile(const char *FileName, LError &error)
{
	std::string detail;
	auto result = d->AddProfile(FileName, detail);
	if (result)
		error.Empty();
	else
		error.Set(LErrorFuncFailed, detail.c_str());
	return result;
}

void ScribeIpc::StopListening()
{
	d->StopListening();
}
