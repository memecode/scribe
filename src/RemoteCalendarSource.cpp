#include "Scribe.h"
#include "Calendar.h"
#include "CalendarView.h"
#include "resdefs.h"

#include "lgi/common/EventTargetThread.h"
#include "lgi/common/Http.h"
#include "lgi/common/vCard-vCal.h"
#include "lgi/common/PopupNotification.h"

#include "Store3CalendarObj.h"

#include <atomic>
#include <cstdlib>

#define DEBUG_REMOTE_CAL	1
#if DEBUG_REMOTE_CAL
#define LOG(...)			LgiTrace(__VA_ARGS__)
#else
#define LOG(...)
#endif

enum Msgs {
	M_LOAD_URI = M_USER + 1000,
	M_LOADED,
	M_ERROR,
};

// IDs must not be reused while a notification for a deleted source may be queued.
static std::atomic<UNativeInt> NextRemoteCalendarEventId{1};

class RemoteCalEvent : public Store3CalendarObj<LDataI>
{
	LDataStoreI *store = NULL;

public:
	RemoteCalEvent(LDataStoreI *s)
	{
		store = s;
		readOnly = true;
	}

	const char *GetClass() override { return "RemoteCalEvent"; }
	LDataStoreI *GetStore() override { return store; }
	bool IsOnDisk() override { return false; }
	bool IsOrphan() override { return false; }
	Store3Status Save(LDataI *Obj = NULL) override
	{
		LAssert(!"remote calendar events are read-only");
		return Store3NotImpl;
	}
	Store3Status Delete(bool ToTrash = true) override { return Store3NotImpl; }
	LDataIt GetList(int id) override { return NULL; }
	LAutoStreamI GetStream(const char *file, int line) override { return LAutoStreamI(); }
};

class RemoteCalendarSourcePriv :
	public LEventTargetThread,
	public LDataStoreI
{
	LString errCache;
	std::atomic<bool> Cancelled{false};

public:
	RemoteCalendarSource *Source = NULL;
	LString Name;
	LString Uri;
	LError err;
	bool Error = false;
	bool Loaded = false;
	
	LArray<RemoteCalendarSource::CallbackInfo> onLoadCallbacks;

	const char *GetClass() override { return "RemoteCalendarSourcePriv"; }

	// Lock before using
	LArray<Calendar*> Events;

	RemoteCalendarSourcePriv(RemoteCalendarSource *src) :
		Source(src),
		LEventTargetThread("RemCalSrcPrv", false)
	{
		Run();
	}

	~RemoteCalendarSourcePriv()
	{
		EndThread();
		for (auto c: Events)
			c->DecRef();
	}

	bool IsCancelled() override { return Cancelled.load(); }
	bool Cancel(bool b = true) override { Cancelled.store(b); return true; }

	uint64 Size() override
	{
		uint64 sz = 0;
		if (Lock(_FL))
		{
			for (auto c: Events)
				sz += c->GetObject()->Size();
			Unlock();
		}
		return sz;
	}

	LDataI *Create(int Type) override
	{
		if (Type == MAGIC_CALENDAR)
			return new RemoteCalEvent(this);
		return NULL;
	}

	const char *GetStr(int id) override
	{
		switch (id)
		{
		case FIELD_ERROR:
			return errCache = err.ToString();
		default:
			break;
		}

		return nullptr;
	}

	LDataFolderI *GetRoot(bool create = false) override
	{
		LAssert(0);
		return NULL;
	}

	Store3Status Move(LDataFolderI *NewFolder, LArray<LDataI*> &Items) override
	{
		LAssert(0);
		return Store3NotImpl;
	}

	Store3Status Delete(LArray<LDataI*> &Items, bool ToTrash) override
	{
		LAssert(0);
		return Store3NotImpl;
	}

	Store3Status Change(LArray<LDataI*> &Items, int PropId, LVariant &Value, LOperator Operator) override
	{
		LAssert(0);
		return Store3NotImpl;
	}

	void Compact(LViewI *Parent, LDataPropI *Props, std::function<void(bool)> OnStatus) override
	{
		LAssert(0);
	}

	void OnEvent(void *Param) override
	{
	}

	bool OnIdle() override
	{
		return true;
	}

	LDataEventsI *GetEvents() override
	{
		LAssert(0);
		return NULL;
	}

	void Post(int m)
	{
		auto app = Source->GetApp();
		if (!app->PostEvent(M_CALENDAR_SOURCE_EVENT,
							(LMessage::Param)Source->EventId,
							(LMessage::Param)m))
			LgiTrace("%s:%i - Failed to post remote calendar event %i.\n", _FL, m);
	}

	LMessage::Result OnEvent(LMessage *Msg) override
	{
		switch (Msg->Msg())
		{
			case M_LOAD_URI:
			{
				LStringPipe out;
				if (auto r = LGetUri(this, &out, &err, Uri))
				{
					VCal imp;
					while (!IsCancelled())
					{
						auto c = new Calendar(Source->GetApp(), Create(MAGIC_CALENDAR));
						if (imp.Import(c->GetObject(), &out))
						{
							c->SetWillDirty(false);

							Auto lck(this, _FL);
							Events.Add(c);
						}
						else
						{
							// This should be the end of the stream...
							c->DecRef();
							break;
						}
					}
					
					if (!IsCancelled())
						Post(M_LOADED);
				}
				else if (!IsCancelled())
				{
					if (!err)
						err.Set(LErrorFuncFailed,
								LString::Fmt("Failed to load calendar URI '%s'", Uri.Get()));
					Post(M_ERROR);
				}
				break;
			}
		}

		return 0;
	}
};

RemoteCalendarSource::RemoteCalendarSource(ScribeWnd *a, const char *id) :
	EventId(NextRemoteCalendarEventId.fetch_add(1))
{
	if (!EventId)
	{
		LgiTrace("%s:%i - Remote calendar event IDs exhausted.\n", _FL);
		LAssert(!"Remote calendar event IDs exhausted.");
	}

	d = new RemoteCalendarSourcePriv(this);
	App = a;
	Id = id;
}

RemoteCalendarSource::~RemoteCalendarSource()
{
	DeleteObj(d);
}

void RemoteCalendarSource::DispatchEvent(LMessage::Param sourceId, LMessage::Param event)
{
	for (auto source: AllSources)
	{
		auto remote = dynamic_cast<RemoteCalendarSource*>(source);
		if (remote && remote->EventId == (UNativeInt)sourceId)
		{
			LMessage msg((int)(NativeInt)event);
			remote->OnEvent(&msg);
			return;
		}
	}
}

#ifdef _DEBUG
bool RemoteCalendarSource::TestEventDispatch(ScribeWnd *app)
{
	bool called = false;
	LAutoPtr<RemoteCalendarSource> source(new RemoteCalendarSource(app));
	source->Display = false;
	source->d->onLoadCallbacks.New().cb = [&called](auto &) { called = true; };
	auto oldId = (LMessage::Param)source->EventId;
	DispatchEvent(oldId, (LMessage::Param)M_LOADED);
	if (!called)
		return false;

	source.Reset();
	called = false;
	DispatchEvent(oldId, (LMessage::Param)M_LOADED);
	if (called)
		return false;

	source.Reset(new RemoteCalendarSource(app));
	source->Display = false;
	source->d->onLoadCallbacks.New().cb = [&called](auto &) { called = true; };
	DispatchEvent(oldId, (LMessage::Param)M_LOADED);
	if (called)
		return false;

	DispatchEvent((LMessage::Param)source->EventId, (LMessage::Param)M_LOADED);
	return called;
}
#endif

const char *RemoteCalendarSource::GetUri()
{
	return d->Uri;
}

void RemoteCalendarSource::SetUri(const char *uri)
{
	d->Uri = uri;
	Write();
	OnChange(false);
}

LString RemoteCalendarSource::ToString()
{
	LString s;
	s.Printf("%p::RemoteCalendarSource(%s, %s)", this, d->Name.Get(), d->Uri.Get());
	return s;
}

bool RemoteCalendarSource::Read()
{
	if (!Id)
		return false;

	LString k = GetKey();
	LXmlTag *t = App->GetOptions()->LockTag(k, _FL);
	if (!t)
		return false;

	char *Col = t->GetAttr("Colour");
	if (Col)
		Colour.Set((uint32_t)atoi64(Col), 32);
	else
		Colour.Empty();

	d->Uri = t->GetAttr(CalendarSource::OptUri);
	auto c = Atoi(t->GetAttr(CalendarSource::OptColour));
	if (c >= 0)
		Colour.c32((uint32_t)c);
	else
		Colour.Empty();
	Display = t->GetAsInt(CalendarSource::OptDisplay);

	App->GetOptions()->Unlock();
	OnChange(false);

	return true;
}

bool RemoteCalendarSource::Write()
{
	LVariant v;

	if (!Id)
	{
		LXmlTag *t = App->GetOptions()->LockTag(OPT_CalendarSources, _FL);
		if (t)
		{
			LString Key;
			for (int i=0; i<100; i++)
			{
				Key.Printf("Source-%i", LRand(10000));
				if (!t->GetChildTag(Key))
				{
					Id = Key;
					break;
				}
			}
			
			App->GetOptions()->Unlock();
		}		
	}
	
	if (!Id)
		return false;

	auto Key = GetKey();
	auto t = App->GetOptions()->LockTag(Key, _FL);
	if (!t)
	{
		App->GetOptions()->CreateTag(Key);
		t = App->GetOptions()->LockTag(Key, _FL);
	}
	if (!t)
		return false;

	SaveAttr(t, CalendarSource::OptUri, d->Uri);
	t->SetAttr(CalendarSource::OptColour, (int64_t) Colour.c32());
	t->SetAttr(CalendarSource::OptDisplay, Display);
	t->SetAttr(CalendarSource::OptObject, GetClass());

	App->GetOptions()->Unlock();

	return true;
}

bool RemoteCalendarSource::Delete()
{
	LString k = GetKey();
	bool r = App->GetOptions()->DeleteTag(k);
	if (r)
		App->SaveOptions();
	else
		LAssert(!"Delete failed.");
	return r;
}

Calendar *RemoteCalendarSource::NewEvent(LError *err)
{
	// Can't create remote events... read only feed.
	if (err)
		err->Set(LErrorReadOnly, "RemoteCalendarSource is read only.");
	return NULL;
}

bool RemoteCalendarSource::Match(char *Email)
{
	return false;
}

void RemoteCalendarSource::ProcessCallback(CallbackInfo &inf)
{
	LArray<TimePeriod> Events;
	if (!Display)
	{
		inf.cb(Events);
		return;
	}

	LDateTime Start = inf.startTs;
	Start.ToUtc();

	LDateTime End = inf.endTs;
	End.ToUtc();

	if (d->Lock(_FL))
	{
		for (auto c: d->Events)
		{
			LDateTime s;
			if (c->GetCalType() == CalEvent &&
				c->GetField(FIELD_CAL_START_UTC, s))
			{
				LArray<TimePeriod> Times;
				if (c->GetTimes(Start, End, Times))
				{
					SetCalendarsSource(c);
					for (auto &t: Times)
					{
						t.src = this;
						Events.Add(t);
					}
				}
			}
		}

		d->Unlock();
	}

	inf.cb(Events);
}

bool RemoteCalendarSource::GetEvents(const LDateTime StartTs,
									 const LDateTime EndTs,
									 GetEventCb Callback)
{
	if (!Callback)
		return false;

	LArray<TimePeriod> Events;
	if (!Display)
	{
		Callback(Events);
		return false;
	}

	if (!d->Loaded)
	{
		d->Loaded = true;
		d->PostEvent(M_LOAD_URI);
		
		if (Callback)
		{
			auto &inf = d->onLoadCallbacks.New();
			inf.startTs = StartTs;
			inf.endTs = EndTs;
			inf.cb = std::move(Callback);
		}
		return true;
	}

	CallbackInfo inf{ StartTs, EndTs, Callback };
	ProcessCallback(inf);
	return true;
}

void RemoteCalendarSource::EditPath(LView *parent, CalendarView *cv)
{
	auto Dlg = new LInput(parent, d->Uri);
	Dlg->DoModal([this, Dlg, cv](auto dlg, auto id)
	{
		if (id)
		{
			SetUri(Dlg->GetStr());
			if (cv)
				cv->OnContentsChanged(this);
		}
	});
}

LColour RemoteCalendarSource::GetColour()
{
	return Colour;
}

void RemoteCalendarSource::SetColour(LColour c)
{
	Colour = c;
}

const char *RemoteCalendarSource::GetName()
{
	return d->Name;
}

void RemoteCalendarSource::OnMouseClick(LMouse &m)
{
	if (m.IsContextMenu())
	{
	}
	else if (m.Down() && m.Left() && Parent)
	{
		int Col = Parent->ColumnAtX(m.x);
		if (Col == 0)
		{
			Display = !Display;
			Update();
			Parent->SendNotify(LNotifyValueChanged);
		}
		else if (Col > 0)
		{
			SetCreateIn(this);
		}
	}
}

void RemoteCalendarSource::OnPaintColumn(LItem::ItemPaintCtx &Ctx, int i, LItemColumn *c)
{
	if (i == 0)
	{
		LRect r = Ctx;
		Ctx.pDC->Colour(Ctx.Back);
		for (int i=0; i<4; i++)
		{
			Ctx.pDC->Box(&r);
			r.Inset(1, 1);
		}
		
		Ctx.pDC->Colour(Colour);
		if (Display)
			Ctx.pDC->Rectangle(&r);
		else
		{
			Ctx.pDC->Box(&r);
			r.Inset(1, 1);
			Ctx.pDC->Colour(Ctx.Back);
			Ctx.pDC->Rectangle(&r);
		}
	}
	else
	{
		bool PathErr = (i == 1 && d->Error);
		if (PathErr)
			Ctx.Fore = LColour::Red;
		LListItem::OnPaintColumn(Ctx, i, c);
		if (PathErr)
		{
			Ctx.pDC->Colour(Ctx.Fore);
			int Cy = Ctx.y1 + (Ctx.Y() >> 1) + 1;
			Ctx.pDC->Line(Ctx.x1, Cy, Ctx.x2, Cy);
		}
	}
}

const char *RemoteCalendarSource::GetText(int i)
{
	if (i == 1)
		return d->Uri;

	return NULL;
}

void RemoteCalendarSource::OnFolderDelete(ScribeFolder *f)
{
}

void RemoteCalendarSource::OnPulse()
{
}

void RemoteCalendarSource::OnChange(bool IsDelete)
{
	Update();

	if (!GetList())
		return;

	auto w = GetList()->GetWindow();
	if (!w)
		return;

	CalendarView *cv = nullptr;
	if (!w->GetViewById(IDC_CALENDAR, cv))
		return;

	if (IsDelete)
		cv->OnSourceDelete(this);
	else
		cv->OnContentsChanged(this);
}

LMessage::Result RemoteCalendarSource::OnEvent(LMessage *Msg)
{
	switch (Msg->Msg())
	{
		case M_LOADED:
		{
			for (auto &inf: d->onLoadCallbacks)
				ProcessCallback(inf);
			d->onLoadCallbacks.Length(0);

			OnChange(false);
			break;
		}
		case M_ERROR:
		{
			LPopupNotification::Message(App, d->err.ToString());
			break;
		}
	}

	return 0;
}


