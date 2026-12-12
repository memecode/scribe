#pragma once

#include <functional>
#include "lgi/common/StringClass.h"

class LView;
class LError;

class ScribeIpc
{
	struct ScribeIpcPriv *d;

public:
	struct Request
	{
		using LFrame = LArray<uint8_t>;

		LString WorkingDirectory;
		LString::Array Arguments;
		
		bool GetOption(const char *name, LString *value = nullptr) const;
		void Swap(Request &other);
		bool Serialize(LFrame &frame, LError &error, bool write);
	};

	static constexpr std::size_t MaxRequestSize = 1024 * 1024;
	static constexpr std::size_t MaxArguments = 1024;
	#if defined(_DEBUG) && !defined(_WIN32)
	static bool TestUnixTransport();
	#endif

	ScribeIpc(LView *view);
	virtual ~ScribeIpc();

	void OnLoad(const char *FileName,
				LString *MulPassword, // Optional output: legacy multi-user login password for mail-store verification.
				// This is called with:
				// - false: if the arguments were successfully passed to 
				//          another running instance of Scribe.
				// - true:  if the arguments should be processed locally.
				std::function<void(bool)> Callback);
	bool AddProfile(const char *FileName, LError &error);
	void StopListening();
	bool OnPulse(std::function<void()> Dispatch);
};