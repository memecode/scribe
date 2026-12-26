#ifdef _DEBUG

#include "lgi/common/Lgi.h"
#include "lgi/common/Mail.h"
#include "lgi/common/SpellCheck.h"
#include "lgi/common/RichTextEdit1.h"
#include "lgi/common/RichTextEdit2.h"
#include "lgi/common/ZlibWrapper.h"

#include "Scribe.h"
#include "resdefs.h"
#include "ScribeUtils.h"
#include "Calendar.h"
#include "Encryption/GnuPG.h"
#include "Store3Mail3/Mail3.h"
#include "LoadMailStoreState.h"
#include "ScribeIpc.h"
#include "PreviewPanel.h"

#ifdef min // win build fix
#undef min
#endif
#ifdef max
#undef max
#endif

extern bool TestImageResizeJobGeneration();

static bool TestEventSinkGeneration()
{
	struct TestSink : public LEventSinkI
	{
		int LastMsg = 0;

		bool PostEvent(int Cmd, LMessage::Param a, LMessage::Param b, int64_t TimeoutMs = -1) override
		{
			LastMsg = Cmd;
			return true;
		}
	};

	TestSink a, b;
	int hnd = LEventSinkMap::Dispatch.AddSink(&a);
	if (!hnd)
		return false;

	unsigned long long gen1 = LEventSinkMap::Dispatch.GetGeneration(hnd);
	if (!gen1)
	{
		LEventSinkMap::Dispatch.RemoveSink(hnd);
		return false;
	}

	if (!LEventSinkMap::Dispatch.PostEventToSink(hnd, gen1, 101))
		return false;
	if (a.LastMsg != 101)
		return false;

	if (!LEventSinkMap::Dispatch.RemoveSink(hnd))
		return false;

	int hnd2 = LEventSinkMap::Dispatch.AddSinkAt(hnd, &b);
	unsigned long long gen2 = LEventSinkMap::Dispatch.GetGeneration(hnd);
	if (hnd2 != hnd || !gen2 || gen2 == gen1)
		return false;

	if (LEventSinkMap::Dispatch.PostEventToSink(hnd, gen1, 102))
		return false;
	if (b.LastMsg != 0)
		return false;

	if (!LEventSinkMap::Dispatch.PostEventToSink(hnd, gen2, 103))
		return false;
	if (b.LastMsg != 103)
		return false;

	if (!LEventSinkMap::Dispatch.RemoveSink(hnd))
		return false;

	return true;
}

#define UnitTestFail()	{ if (Callback) Callback(false); return; }
#define UnitTestPass()	{ if (Callback) Callback(true); return; }

class NoSaveOptions : public LOptionsFile
{
	bool Serialize(bool Write) { return true; }
public:
	NoSaveOptions(LOptionsFile *opts) :
		LOptionsFile(PortableMode, AppName)
	{
	}
};

struct ScribeUnitTest
{
	uint64_t StartTs = 0;
	int Timeout = 5000;

	virtual ~ScribeUnitTest() {}
	virtual void OnTimeout() {}
	virtual void Run(std::function<void(bool)> Callback) = 0;

	virtual void OnPulse()
	{
		if (StartTs != 0 &&
			LCurrentTime() - StartTs >= Timeout)
		{
			LgiTrace("%s:%i - UnitTest timed out.\n", _FL);
			StartTs = 0;
			OnTimeout();
		}
	}
};

struct UnitTestState :
	public LView::ViewEventTarget,
	public LThread,
	public LCancel
{
	ScribeWnd *App = NULL;
	NoSaveOptions *Opts = NULL;
	std::function<void(bool)> Callback;
	LArray<ScribeUnitTest*> Tests;
	LAutoPtr<ScribeUnitTest> t;
	bool Status = true;
	bool IsFinished = false;

	// Old app state..
	LAutoPtr<LOptionsFile> OldOpts;
	LArray<LMailStore> OldFolders;

	UnitTestState(ScribeWnd *app, std::function<void(bool)> callback);
	~UnitTestState();

	LMessage::Result OnEvent(LMessage *Msg) override;
	bool Iterate();
	bool Done();
	int Main() override;
	LDataStoreI *CreateTestMail3();

	// Wrappers for protected elements:
	LArray<LMailStore> &GetFolders() { return App->Folders; }
	ScribeWndPrivate *Priv() { return App->d; }
	void UnLoadFolders()
	{
		OldOpts = App->d->Options;
		App->d->Options.Reset(Opts = new NoSaveOptions(OldOpts));

		OldFolders.Swap(App->Folders);
		App->UnLoadFolders();
	}
};

// Basic load mail3 folder...
struct LoadMailStore1 : public ScribeUnitTest
{
	UnitTestState *s;
	LString folderPath;
	bool GotCallback = false;
	std::function<void(bool)> Callback;

	LoadMailStore1(UnitTestState *state) : s(state)
	{
		s->UnLoadFolders();
	}

	~LoadMailStore1()
	{
		if (folderPath)
		{
			s->UnLoadFolders();

			LFile::Path p = folderPath;
			FileDev->RemoveFolder((p / "..").c_str(), true);
		}
		LAssert(GotCallback);
	}

	// Do operations on mail store before we try and load it...
	virtual void OnMailStore(LDataStoreI *store) {}
	virtual void ConfigureLoadMailStoreState(LoadMailStoreState *state) {}

	void OnTimeout()
	{
		GotCallback = true;
		Callback(false); // This should delete 'this'
	}

	void Run(std::function<void(bool)> cb)
	{
		Callback = cb;

		if (auto store = s->CreateTestMail3())
		{
			folderPath = store->GetStr(FIELD_NAME);
			OnMailStore(store);
			delete store;
		}

		// Setup the options saying what folders to load...
		s->Opts->CreateTag(OPT_MailStores);
		auto MailStores = s->Opts->LockTag(OPT_MailStores, _FL);
		if (MailStores == NULL)
			UnitTestFail();

		auto ms = MailStores->CreateTag(OPT_MailStore);
		ms->SetAttr(OPT_MailStoreLocation, folderPath);
		ms->SetAttr(OPT_MailStoreDisable, "0");
		ms->SetAttr(OPT_MailStoreName, "testing");

		s->Opts->Unlock();
		if (!ms)
			UnitTestFail();

		// Try the load...
		if (auto state = new LoadMailStoreState(s->App, [this](auto status)
			{
				GotCallback = true;

				auto &Folders = s->GetFolders();
				if (Folders.Length() == 0)
					UnitTestFail()

					bool found = false;
				for (auto &f: Folders)
				{
					if (f.Path == folderPath &&
						f.Store != NULL)
					{
						found = true;
						break;
					}
				}
				if (!found)
					UnitTestFail();

				Callback(status);
			})
			)
		{
			ConfigureLoadMailStoreState(state);
			state->Start();
		}
	}
};

// This tests the DB schema upgrade functionality of the mail3 store.
struct LoadMailStore2 : public LoadMailStore1
{
	LoadMailStore2(UnitTestState *state) :
		LoadMailStore1(state)
	{
	}

	void OnMailStore(LDataStoreI *store) override
	{
		auto ms3 = dynamic_cast<LMail3Store*>(store);
		if (!ms3)
			UnitTestFail();

		// Delete a field from the database so that we force an "upgrade"
		LMail3Store::LStatement s(ms3, "alter table Calendar rename column DateModified to DateMod");
		if (!s.Exec())
			UnitTestFail();
	}

	// This is a simple placeholder dialog to simulate asking the user to
	// upgrade the mail store. It then returns a 'Yes' to the callback after
	// a few seconds.
	struct UpgradeYes : public LWindow
	{
		UnitTestState *s;
		LoadMailStoreState::IntCb Cb;

		UpgradeYes(UnitTestState *state, LoadMailStoreState::IntCb cb) :
			s(state),
			Cb(cb)
		{
			Name("Upgrade Dlg");

			// Just needs to be open long enough to run the msg loop a bit.
			SetPulse(500);

			LRect r(0, 0, 100, 100);
			SetPos(r);
			MoveSameScreen(s->App);

			if (Attach(NULL))
				Visible(true);
		}

		void OnPulse()
		{
			Cb(IDYES);
			Quit();
		}
	};

	void ConfigureLoadMailStoreState(LoadMailStoreState *state) override
	{
		state->AskStoreUpgrade = [this](auto path, auto detail, auto cb)
		{
			new UpgradeYes(s, cb);
		};
	}
};

// Test all the libraries that Scribe uses:
//		- libjpeg
//      - libpng
//      - zlib
//      - libchardet
//      - lunasvg
//      - libiconv
//      - libntlm
//      - bzip2
//      - btree
struct LibraryTest : public ScribeUnitTest, public LDom
{
	UnitTestState *s = nullptr;

	LibraryTest(UnitTestState *state) : s(state)
	{
	}

	const char *GetClass() override { return "LibraryTest"; }

	bool GetVariant(const char *Name, LVariant &Value, const char *Array = NULL) override
	{
		if (!Stricmp(Name, "SizeRequest"))
		{
			Value = "-1,64";
			return true;
		}

		return false;
	}

	void Run(std::function<void(bool)> Callback) override
	{
		LFile::Path p(LSP_APP_INSTALL);
		auto testFolder = p / ".." / "test";
		auto images = testFolder / "Images";
		if (!images.Exists())
			UnitTestFail();

		// Test libjpeg
		auto jpeg = GdcD->Load(images / "test.jpg");
		if (!jpeg)
			UnitTestFail();

		// Test libpng
		auto png = GdcD->Load(images / "test.png");
		if (!png)
			UnitTestFail();

		// Test lunasvg
		auto svg = GdcD->Load(images / "test.svg", false, this);
		if (!svg)
			UnitTestFail();

		// Test zlib
		Zlib zlib;
		LZlibFile zFile(&zlib);
		LString compressedFile = (testFolder / "type_check.z").GetFull();
		auto inputData = LReadFile((testFolder / "type_check.py").c_str());
		if (!zFile.Open(compressedFile, O_WRITE ))
			UnitTestFail();
		auto wr = zFile.Write(inputData.Get(), inputData.Length());
		zFile.Close();
		if (!zFile.Open(compressedFile, O_READ ))
			UnitTestFail();
		auto outputData = zFile.Read();
		if (outputData != inputData)
			UnitTestFail();
		zFile.Close();
		FileDev->Delete(compressedFile);

		// Test libchardet
		uint8_t shiftJISBytes[] = { 0x82, 0xB1, 0x82, 0xF1,
									0x82, 0xC9, 0x82, 0xbf,
									0x82, 0xcd };
		LString shiftJIS((char*)shiftJISBytes, sizeof(shiftJISBytes));
		auto cs = DetectCharset(shiftJIS);
		if (!cs.Equals("Shift_JIS"))
			UnitTestFail();

		// Test libiconv
		auto w = (char16*)LNewConvertCp(LGI_WideCharset, shiftJISBytes, "shift_jis", sizeof(shiftJISBytes));
		if (!w)
			UnitTestFail();
		auto match = L"こんにちは";
		if (Stricmp(w, match))
			UnitTestFail();

		// Test libntlm
		// Test bzip2
		// Test btree

		UnitTestPass();
	}
};

struct RemoteCalendarDispatchTest : public ScribeUnitTest
{
	UnitTestState *s;

	RemoteCalendarDispatchTest(UnitTestState *state) : s(state) {}

	void Run(std::function<void(bool)> callback) override
	{
		callback(RemoteCalendarSource::TestEventDispatch(s->App));
	}
};

static bool TestImapResponse()
{
	MailIMap imap;
	LArray<MailIMap::StrRange> ranges;
	char progress[] = "* OK [INPROGRESS (\"A0014\" 66 72)] Processed 91%\r\nA0014 OK Fetch completed\r\n";
	const auto lineLen = (ssize_t)(strstr(progress, "\r\n") - progress + 2);

	char partial[] = "* OK [INPROGRESS (\"A0014\" 66 72)] Processed 91%\r";
	if (imap.ParseImapResponse(partial, strlen(partial), ranges, 2) != 0 ||
		imap.ParseImapResponse(progress, strlen(progress), ranges, 2) != lineLen ||
		ranges.Length() != 2 ||
		ranges[0].Len() != 2 ||
		strncmp(progress + ranges[0].Start, "OK", 2) ||
		strncmp(progress + lineLen, "A0014 OK", 8))
		return false;

	char fetch[] = "* 1 FETCH (UID 42 BODY[] {5}\r\nhello)\r\nA0014 OK Fetch completed\r\n";
	const auto fetchLen = (ssize_t)(strstr(fetch, "A0014") - fetch);
	if (imap.ParseImapResponse(fetch, strlen(fetch), ranges, 2) != fetchLen ||
		ranges.Length() != 6 ||
		ranges[5].Len() != 5 ||
		strncmp(fetch + ranges[5].Start, "hello", 5))
		return false;

	char bye[] = "* BYE\r\nA0014 OK Fetch completed\r\n";
	if (imap.ParseImapResponse(bye, strlen(bye), ranges, 2) != 7 ||
		ranges.Length() != 2 || ranges[1].Len() != 0)
		return false;

	struct TestSocket : LSocketI
	{
		const char *response = "* 1 FETCH (UID 42 BODY[] {5}\r\nhello)\r\n"
							   "* OK [INPROGRESS (\"A0001\" 66 72)] Processed 91%\r\n"
							   "A0001 OK Fetch completed\r\n";
		bool open = true;
		const char *GetClass() override { return "TestSocket"; }
		bool GetLocalIp(char *) override { return false; }
		bool IsOpen() override { return open; }
		ssize_t Read(void *buffer, ssize_t size, int) override
		{
			auto len = std::min(size, (ssize_t)strlen(response));
			if (!len)
			{
				open = false;
				return -1;
			}
			memcpy(buffer, response, len);
			response += len;
			return len;
		}
		ssize_t Write(const void *, ssize_t size, int) override { return size; }
	};
	struct TestImap : MailIMap
	{
		void SetSocket(LSocketI *socket) { Socket.Reset(socket); }
	};
	TestImap client;
	client.SetSocket(new TestSocket);
	bool received = false;
	LError error;
	auto callback = [](MailIMap *, uint32_t msg, MailIMap::StrMap &parts, void *data)
	{
		auto uid = parts.Find("UID");
		auto body = parts.Find("BODY[]");
		*(bool *)data = msg == 1 && uid && body && !strcmp(uid, "42") && !strcmp(body, "hello");
		return *(bool *)data;
	};
	return client.Fetch(true, "42", "UID BODY.PEEK[]", callback, &received, NULL, 5, &error) == 1 &&
		   received && !error;
}

struct ImapResponseTest : public ScribeUnitTest
{
	void Run(std::function<void(bool)> callback) override
	{
		callback(TestImapResponse());
	}
};

struct PreviewHeaderLayoutTest : public ScribeUnitTest
{
	void Run(std::function<void(bool)> callback) override
	{
		callback(LPreviewPanel::TestHeaderLayout());
	}
};

struct MailTabLayoutTest : public ScribeUnitTest
{
	UnitTestState *s;

	MailTabLayoutTest(UnitTestState *state) : s(state) {}

	bool CheckEditor(TRteEditCtrl editor)
	{
		LAutoPtr<LDataStoreI> store(s->CreateTestMail3());
		if (!store)
			return false;

		auto object = store->Create(MAGIC_MAIL);
		if (!object)
			return false;

		object->SetInt(FIELD_FLAGS, MAIL_CREATED);
		auto mail = new Mail(s->App, object);
		s->App->SetEditCtrl(editor);
		auto ui = dynamic_cast<MailUi*>(mail->DoUI());
		bool ok = ui != nullptr;
		LTabView *tabs = nullptr;
		if (ok)
			ok = ui->GetViewById(IDC_MAIL_UI_TABS, tabs) && tabs;

		if (ok)
		{
			for (int round = 0; round < 2 && ok; round++)
			{
				if (round)
				{
					auto pos = tabs->GetPos();
					pos.x2 += 37;
					pos.y2 += 29;
					tabs->SetPos(pos);
				}

				tabs->Value(4);
				auto paddedPage = tabs->GetCurrent()->GetPos();
				paddedPage.Inset(3, 3);
				for (int i = 0; i < 4 && ok; i++)
				{
					tabs->Value(i);
					auto page = tabs->GetCurrent();
					LViewI *content = nullptr;
					switch (i)
					{
						case 0: content = ui->GetDoc(sTextPlain); break;
						case 1: content = ui->GetDoc(sTextHtml); break;
						case 2: content = ui->GetAttachments(); break;
						case 3: ui->GetViewById(IDC_INTERNET_HEADER, content); break;
					}

					ok = page && content && page->GetPos() == paddedPage;
					if (ok)
					{
						auto expected = page->GetClient();
						ok = expected.Valid() && content->GetPos() == expected;
						if (i == 1)
							ok = ok && (editor == EDIT_RTE1
								? dynamic_cast<Rte1::LRichTextEdit*>(content) != nullptr
								: dynamic_cast<Rte2::LRichTextEdit*>(content) != nullptr);
					}
				}
			}
		}

		delete ui;
		mail->DecRef();
		return ok;
	}

	void Run(std::function<void(bool)> callback) override
	{
		auto previous = s->App->GetEditCtrl();
		bool ok = CheckEditor(EDIT_RTE1) && CheckEditor(EDIT_RTE2);
		s->App->SetEditCtrl(previous);
		callback(ok);
	}
};

struct ThreadingRegressionTest : public ScribeUnitTest
{
	UnitTestState *s;

	ThreadingRegressionTest(UnitTestState *state) : s(state) {}

	void Run(std::function<void(bool)> callback) override
	{
		callback(BayesianFilter::TestThreadSynchronization(s->App) &&
				 GpgConnector::TestPendingJobs() &&
				 GpgConnector::TestJobGeneration() &&
				 TestEventSinkGeneration() &&
				 TestImageResizeJobGeneration());
	}
};

struct MimeTreeTest : public ScribeUnitTest
{
	UnitTestState *s;
	Mail *m = NULL;
	ThingUi *ui = NULL;
	std::function<void(bool)> callback;
	int step = 0;
	const char16 *htmlContent = L"This is the content";
	const char *content1 = "content1";
	const char *content2 = "content2";

	const char *GetClass() { return "MimeTreeTest"; }
	
	MimeTreeTest(UnitTestState *state) : s(state)
	{
	}

	void Run(std::function<void(bool)> cb)
	{
		callback = cb;
		m = s->App->CreateMail();
		ui = m->DoUI();
	}

	LString CreateTmp(const char *name)
	{
		LFile::Path p(ScribeTempPath());
		LString leaf;
		leaf.Printf("%s.txt", name);
		p += leaf;

		LFile f;
		if (f.Open(p.GetFull(), O_WRITE))
		{
			f.SetSize(0);
			for (int i=0; i<5; i++)
				f.Print("%s\n", name);
			f.Close();
		}

		return p.GetFull();
	}

	void OnComplete(bool status, const char *errMsg)
	{
		if (!status)
			LgiTrace("%s:%i - %s failed: %s\n", _FL, GetClass(), errMsg);
		else
			LgiTrace("%s - %s passed\n", GetClass(), errMsg);
		if (callback)
			callback(status);
	}

	void Dump(LMime &m, int depth = 0)
	{
		auto indent = LString(" ") * (depth<<2);
		auto mimetype = m.LGetMimeType();
		auto filename = m.LGetFileName();
		LgiTrace("%sseg:%s fn=%s\n", indent.Get(), mimetype.Get(), filename.Get());
		for (int i=0; i<m.Length(); i++)
			Dump(*m[i], depth+1);
	}

	bool Check(LMime &m, LString content)
	{
		auto s = m.GetData();
		if (!s)
			return false;
		LArray<char> data;
		data.Length(s->GetSize());
		auto rd = s->Read(data.AddressOf(), s->GetSize());
		return Strnstr(data.AddressOf(), content.Get(), rd) != NULL;
	}

	void OnMime(LMime &m)
	{
		Dump(m);

		auto type = m.LGetMimeType();
		if (Stricmp(type.Get(), sMultipartMixed))
			return OnComplete(false, "wrong root node type");
		if (m.Length() == 0)
			return OnComplete(false, "no child segs");

		LMime *html = NULL;
		LArray<LMime*> others, attachments;
		for (int i=0; i<m.Length(); i++)
		{
			auto c = m[i];
			type = c->LGetMimeType();
			auto fn = c->LGetFileName();
			if (type.Equals(sTextHtml))
				html = c;
			else if (fn && type.Equals(sTextPlain))
				attachments.Add(c);
			else
				others.Add(c);
		}

		if (!html)
			return OnComplete(false, "missing html.");
		if (others.Length())
			return OnComplete(false, "should be no other segs.");
		if (attachments.Length() != 2)
			return OnComplete(false, "wrong attachment count.");

		if (!Check(*html, htmlContent))
			return OnComplete(false, "html missing the right content");
		for (auto a: attachments)
		{
			if (!Check(*a, content1) &&
				!Check(*a, content2))
				return OnComplete(false, "attachment missing content.");
		}

		OnComplete(true, "success");
	}

	void OnPulse()
	{
		switch (step)
		{
			case 0:
			{
				if (!ui)
					break;
				step++;

				LEdit *e;
				if (ui->GetViewById(IDC_ENTRY, e))
				{
					e->Name("fret@memecode.com");
					e->SendNotify(LNotifyReturnKey);
				}
				ui->SetCtrlName(IDC_SUBJECT, GetClass());
			
				MailUi *mailui = dynamic_cast<MailUi*>(ui);
				if (!mailui)
					LAssert(!"Not a MailUi?");
				else
				{
					mailui->AttachFile(CreateTmp(content1));
					mailui->AttachFile(CreateTmp(content2));

					auto html = mailui->GetDoc(sTextHtml);
					if (html)
					{
						auto edit = dynamic_cast<Rte1::LRichTextEdit*>(html);
						if (edit)
							edit->Insert(0, htmlContent, StrlenW(htmlContent)); 
					}
				}
				break;
			}
			case 1:
			{
				step++;
				ui->OnSave();
				ui->Quit();
				break;
			}
			case 2:
			{
				step++;
				LAutoPtr<LStreamI> stream(new LStringPipe);
				auto result = m->Export(stream, sMimeMessage, [this](auto prog, auto mime)
				{
					LMime parser;
					auto sz = mime->GetSize();
					mime->SetPos(0);
					if (!parser.Text.Decode.Pull(mime))
						OnComplete(false, "mime decode failed");
					else
						OnMime(parser);
				});
				if (result.status == Store3Error)
					OnComplete(false, "mail export failed");
				break;
			}
		}

		ScribeUnitTest::OnPulse();
	}
};

// Integration test for script downloads (docs/threading-issues.md issue 1):
// runs the full GetUri path through the script engine, tracks the download in
// d->ScriptDownloads, and verifies shutdown coordination.
struct ScriptDownloadTest : public ScribeUnitTest
{
	UnitTestState *s;
	std::function<void(bool)> Callback;
	LStringPipe Pipe;
	LStream *SavedConsole = NULL;
	LScript *TestScript = NULL;
	std::weak_ptr<int> SavedLifetime;
	LString Output;
	int step = 0;
	int idlePulses = 0;

	ScriptDownloadTest(UnitTestState *state) : s(state)
	{
		Timeout = 10000;
	}

	const char *GetClass() { return "ScriptDownloadTest"; }

	static constexpr const char *ScriptSource =
		"function cb(App, Uri, Result, Data, UserData)\n"
		"{\n"
		"	if (Result)\n"
		"		Print(\"cb_ok:\" + UserData + \"\\n\");\n"
		"	else\n"
		"		Print(\"cb_fail:\" + UserData + \"\\n\");\n"
		"}\n"
		"function u1(App, Uri, Result, Data, UserData) { cb(App, Uri, Result, Data, UserData); }\n"
		"function u2(App, Uri, Result, Data, UserData) { cb(App, Uri, Result, Data, UserData); }\n"
		"function u3(App, Uri, Result, Data, UserData) { cb(App, Uri, Result, Data, UserData); }\n";

	void OnComplete(bool status, const char *errMsg)
	{
		if (!status)
			LgiTrace("%s:%i - %s failed: %s\n", _FL, GetClass(), errMsg);
		Cleanup();
		if (Callback)
			Callback(status);
	}

	void Cleanup()
	{
		auto d = s->Priv();

		if (SavedConsole)
		{
			d->Engine->SetConsole(SavedConsole);
			SavedConsole = NULL;
		}

		if (!SavedLifetime.expired())
		{
			if (auto l = SavedLifetime.lock())
				d->ScriptDownloadLifetime = l;
			SavedLifetime = std::weak_ptr<int>();
		}

		if (TestScript)
		{
			d->Scripts.Delete(TestScript);
			delete TestScript;
			TestScript = NULL;
		}
	}

	bool StartDownload(const char *uri, const char *userData)
	{
		LScriptArguments Args(NULL);
		Args.Add(new LVariant(uri));
		Args.Add(new LVariant(userData));
		Args.Add(new LVariant(userData)); // GetUri third argument is UserData
		if (!s->App->CallMethod("GetUri", Args))
			return false;
		return Args.GetReturn()->CastInt32() != 0;
	}

	bool HasOutput(const char *marker)
	{
		return strstr(Output.Get(), marker) != NULL;
	}

	void Run(std::function<void(bool)> cb)
	{
		Callback = cb;
		auto d = s->Priv();

		// Print() writes to the engine console stream, so capture it here.
		if (!d->Engine)
			return OnComplete(false, "no script engine");
		SavedConsole = d->Engine->GetConsole();
		if (!SavedConsole)
			return OnComplete(false, "script engine has no console");
		d->Engine->SetConsole(&Pipe);

		TestScript = new LScript;
		if (!d->Engine->Compile(TestScript->Code, LScribeScript::Inst, ScriptSource, "unittest", NULL))
			return OnComplete(false, "failed to compile test script");
		d->Scripts.Add(TestScript);
		if (d->Scripts.Length() == 0)
			return OnComplete(false, "failed to add test script");

		if (!StartDownload("http://127.0.0.1:1/u1", "u1"))
			return OnComplete(false, "GetUri failed to start download");
		if (d->ScriptDownloads.Length() != 1)
			return OnComplete(false, "download is not tracked");

		step = 1;
	}

	void OnPulse()
	{
		Output += Pipe.Pop();
		auto d = s->Priv();

		switch (step)
		{
			case 1: // Wait for the worker to finish, reap, and callback on the app thread
			{
				if (!HasOutput("cb_fail:u1"))
					break;
				d->ReapScriptDownloads();
				if (d->ScriptDownloads.Length() != 0)
					return OnComplete(false, "download not reaped after completion");
				step = 2;
				break;
			}

			case 2: // Shutdown coordination
			{
				SavedLifetime = d->ScriptDownloadLifetime;
				if (!StartDownload("http://127.0.0.1:1/u2", "u2"))
					return OnComplete(false, "GetUri failed before shutdown");
				if (d->ScriptDownloads.Length() != 1)
					return OnComplete(false, "shutdown download is not tracked");

				d->ReapScriptDownloads(true);
				if (d->ScriptDownloadLifetime)
					return OnComplete(false, "lifetime not reset on shutdown");
				if (d->ScriptDownloads.Length() != 0)
					return OnComplete(false, "download not reaped on shutdown");

				if (StartDownload("http://127.0.0.1:1/u3", "u3"))
					return OnComplete(false, "GetUri ran during shutdown");

				idlePulses = 4; // allow any pre-shutdown callback event to drain
				step = 3;
				break;
			}

			case 3:
			{
				if (--idlePulses <= 0)
				{
					if (HasOutput("u2") || HasOutput("u3"))
						return OnComplete(false, "callback fired during shutdown");
					return OnComplete(true, "success");
				}
				break;
			}
		}

		ScribeUnitTest::OnPulse();
	}

	void OnTimeout()
	{
		OnComplete(false, "timed out");
	}
};

UnitTestState::UnitTestState(ScribeWnd *app, std::function<void(bool)> callback) :
	LView::ViewEventTarget(app, M_UNIT_TEST_TICK),
	LThread("UnitTestState"),
	App(app),
	Callback(callback)
{
	// Tests.Add(new LoadMailStore1(this));
	// Tests.Add(new LoadMailStore2(this));
	// Tests.Add(new MimeTreeTest(this));
	Tests.Add(new LibraryTest(this));
	Tests.Add(new ImapResponseTest);
	Tests.Add(new PreviewHeaderLayoutTest);
	Tests.Add(new MailTabLayoutTest(this));
	Tests.Add(new RemoteCalendarDispatchTest(this));
	Tests.Add(new ThreadingRegressionTest(this));
	Tests.Add(new ScriptDownloadTest(this));

	LgiTrace("%s:%i - Starting with " LPrintfInt64 " unit tests.\n", _FL, Tests.Length());
	Run();
}

UnitTestState::~UnitTestState()
{
	Cancel();

	// Restore app state...
	if (OldOpts)
		App->d->Options = OldOpts;

	if (OldFolders.Length())
		OldFolders.Swap(App->Folders);

	WaitForExit();
}

LMessage::Result UnitTestState::OnEvent(LMessage *Msg)
{
	if (!IsFinished &&
		Msg->Msg() == M_UNIT_TEST_TICK)
	{
		if (t)
			t->OnPulse();
		else
			Iterate();
	}
	return 0;
}

bool UnitTestState::Iterate()
{
	if (Tests.Length() == 0)
		return Done();

	t.Reset(Tests[0]);
	Tests.DeleteAt(0, true);
	t->StartTs = LCurrentTime();
	LgiTrace("%s:%i - Running unit test..\n", _FL);
	t->Run([this](auto ok)
		{
			LgiTrace("%s:%i - Unit test status: %i\n", _FL, ok);
			Status &= ok;
			t.Reset(); // Reset for the next unit test.
		});

	return true;
}

bool UnitTestState::Done()
{
	// Stop more tick events..
	IsFinished = true;
	Cancel();

	if (Callback)
		Callback(Status);

	delete this;
	return true;
}

int UnitTestState::Main()
{
	while (!IsCancelled())
	{
		PostEvent(M_UNIT_TEST_TICK);
		LSleep(500);
	}

	return 0;
}

LDataStoreI *UnitTestState::CreateTestMail3()
{
	LFile::Path p(ScribeTempPath());
	p += "UnitTesting";
	if (!p.Exists())
		FileDev->CreateFolder(p.c_str());
	p += "Folders.mail3";

	return App->CreateDataStore(p.c_str(), true);
}

void ScribeWnd::UnitTests(std::function<void(bool)> Callback)
{
	new UnitTestState(this, Callback);
}

#endif
