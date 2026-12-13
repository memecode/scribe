#include "lgi/common/Lgi.h"
#include "ScribeIpc.h"

struct ScribeIpcPriv
{
	LString fileName;
	std::function<void(bool)> callback;
};

///////////////////////////////////////////////////////////////
bool ScribeIpc::Request::GetOption(const char *name, LString *value = nullptr) const
{
	return false;
}

void ScribeIpc::Request::Swap(Request &other)
{
}

bool ScribeIpc::Request::Serialize(LFrame &frame, LError &error, bool write)
{
	return false;
}

///////////////////////////////////////////////////////////////
ScribeIpc::ScribeIpc(LView *view)
{
	d = new ScribeIpcPriv();
}

ScribeIpc::~ScribeIpc()
{
	delete d;
}

void ScribeIpc::OnLoad(	const char *FileName,
						std::function<void(bool)> Callback)
{
	d->fileName = FileName;
	d->callback = Callback;
}

bool ScribeIpc::AddProfile(const char *FileName, LError &error)
{
	return false;
}

void ScribeIpc::StopListening()
{
}

bool ScribeIpc::OnPulse(std::function<void()> Dispatch)
{
	return false;
}
