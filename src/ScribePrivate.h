/*hdr
**      FILE:           ScribePrivate.h
**      AUTHOR:         Matthew Allen
**      DATE:           22/10/97
**      DESCRIPTION:    Scribe email application
**
**      Copyright (C) 1998-2002 Matthew Allen
**              fret@memecode.com
*/

// Includes

#ifndef __SCRIBE_PRIVATE__
#define __SCRIBE_PRIVATE__

#include "lgi/common/XmlTreeUi.h"
#include "lgi/common/CheckBox.h"
#include "lgi/common/TabView.h"
#include "lgi/common/RadioGroup.h"
#include "lgi/common/Panel.h"
#include "lgi/common/SoftwareUpdate.h"

// Defines
#define SCRIBE_TOOLBAR_BORDER_SPACING_PX	3

// Externs
class ScribeWnd;
extern const char *AppName;
extern char HelpFile[];
extern const char *DefaultFolderNames[];
extern const char AuthorEmailAddr[];
extern const char AuthorHomepage[];
extern const char ApplicationHomepage[];
extern const char FaqHomepage[];
extern Store3ItemTypes DefaultFolderTypes[];
extern const char *DefaultRfXml;
extern int DefaultFilterFields[];
extern char MailToStr[];
extern char SubjectStr[];
extern char ContentTypeDefault[];
extern bool OptionSizeInKiB;
extern bool ShowRelativeDates;
extern uchar DateTimeFormats[7];

enum SoftwareStatus
{
	SwError,
	SwCancel,
	SwOutOfDate,
	SwUpToDate
};

extern void SetRecipients(ScribeWnd *App, char *Start, LDataIt l, EmailAddressType CC);
extern void IsSoftwareUpToDate(ScribeWnd *Parent,
								bool WithUI,
								bool IncBetas,
								std::function<void(SoftwareStatus, LSoftwareUpdate::UpdateInfo*)> callback);
extern void UpgradeSoftware(const LSoftwareUpdate::UpdateInfo *Info,
								ScribeWnd *Parent,
								bool WithUI,
								std::function<void(bool)> Callback);
extern void SoftwareUpdate(ScribeWnd *Parent,
								bool WithUI,
								bool IncBetas,
								std::function<void(bool goingToUpdate)> callback);

// Mime types
extern char sMimeVCard[];
extern char sMimeVCalendar[];
extern char sMimeICalendar[];
extern char sMimeMbox[];
extern char sMimeLgiResource[];
extern char sMimeMessage[];
extern char sMimeXml[];

// Default templates
extern const char TextReplyTemplate[];
extern const char HtmlBodyAsTextTemplate[];
extern const char HtmlBodyAsHtmlTemplate[];

////////////////////////////////////////////////////////////////////////////////////////////
// Functions

// Misc
extern int SizeOfFile(char *FileName);
extern char *OsName();
extern LString GetFullAppName(bool Platform = true);
extern void LogMsg(char *str, ...);
extern LStringPipe ScribeInitTraceStore;

// Dnd and clipboard format for an array of "Thing*"
extern const char ScribeThingList[];
#define ScribeThingMagic			"thng"
#define ScribeFolderMagic			"fldr"
class ScribeClipboardFmt
{
	char Magic[4];
	OsProcessId ProcessId;
	uint32_t Len;
	union {
		Thing *Things[1]; // 'Len' long...
		ScribeFolder *Folders[1];
	};
	static bool Is(const char *Type, void *Ptr, size_t Len);

public:
	static ScribeClipboardFmt *Alloc(bool ForFolders, size_t Size);
	static ScribeClipboardFmt *Alloc(List<Thing> &Lst);
	static ScribeClipboardFmt *Alloc(LArray<Thing*> &Arr);
	static bool IsThing(void *Ptr, size_t Bytes) { return Is(ScribeThingMagic, Ptr, Bytes); }
	static bool IsFolder(void *Ptr, size_t Bytes) { return Is(ScribeFolderMagic, Ptr, Bytes); }
	size_t Sizeof();
	uint32_t Length() { return Len; }
	
	Thing *ThingAt(size_t Idx, Thing *Set = NULL);
	ScribeFolder *FolderAt(size_t Idx, ScribeFolder *Set = NULL);
};

extern LToolBar *LoadToolbar(LView *Parent, const char *File);
extern LString ScribeGetFileMimeType(const char *File);
// extern void UpgradeRfOption(ObjProperties *Opts, const char *New, const char *Old, const char *Default);
extern ScribeFolder *CastFolder(LDataI *f);
extern int MakeOpenFlags(ScribeAccount *a, bool Send);

extern bool HasEmoji(char *Txt);
extern bool HasEmoji(uint32_t *Txt);
extern LAutoWString TextToEmoji(uint32_t *Txt, bool IsHtml);
// Scripting
extern bool OnFilterScript(Filter *f, Mail *m, const char *script);
extern bool OnToolScript(ScribeWnd *App, const char *File);

////////////////////////////////////////////////////////////////////////////////////////////
// Classes
class MailTree;
class ScribeWnd;
class Mail;
class Contact;
class MailUi;
class ScribeFolder;
class ContactUi;
class FolderPropertiesDlg;
class ScribeAccount;
class Filter;
class Attachment;
class Calendar;
class CalendarSource;

class ScribeApp : public LApp
{
public:
	int Status;

	ScribeApp(OsAppArguments &AppArgs, LAppArguments *Opts);
};


////////////////////////////////////////////////////////////////////////
extern ItemFieldDef MailFieldDefs[];
extern ItemFieldDef ContactFieldDefs[];
extern ItemFieldDef CalendarFields[];
extern ItemFieldDef FilterFieldDefs[];
extern ItemFieldDef *GetFieldDefByName(char *Name);
extern ItemFieldDef *GetFieldDefById(int Id);

////////////////////////////////////////////////////////////////////////
// extern void StorageCount(StorageItem *Store, Counter &c);
class ContactUi : public ThingUi, public LResourceLoad
{
protected:
	Contact *Item;
	LList *Lst;
	class LContactImage *ImgView;

	bool InitField(int Id, const char *Name);
	bool SaveField(int Id, const char *Name);

public:
	ContactUi(Contact *item);
	~ContactUi();

	void OnLoad() override;
	void OnSave() override;
	void OnDestroy() override;
	int OnNotify(LViewI *Col, const LNotification &n) override;
	LMessage::Result OnEvent(LMessage *Msg) override;
	void OnPulse() override;
};

/////////////////////////////////////////////////////////////
#define DefaultMarkColour		(MarkColours32[5])
#define IDM_MARK_MAX			8

#define IDM_UNMARK				30000
#define IDM_MARK_ALL			30001
#define IDM_SELECT_NONE			30002
#define IDM_SELECT_ALL			30003
#define IDM_MARK_BASE			30100
#define IDM_MARK_SELECT_BASE	30200
#define IDM_IDENTITY_BASE		30300

enum MarkedState
{
	MS_None,
	MS_One,
	MS_Multiple
};

extern uint32_t MarkColours32[IDM_MARK_MAX];
extern LSubMenu *BuildMarkMenu(	LSubMenu *MarkMenu,
								MarkedState MarkState,
								uint32_t SelectedMark,
								bool None = false,
								bool All = false,
								bool Select = false);

class AddressList : public LList
{
	ScribeWnd *App;
	
public:
	AddressList(ScribeWnd *app, int id, int x, int y, int cx, int cy, const char *name = "List");

	const char *GetClass() override { return "AddressList"; }

	void OnCreate() override;
	bool OnKey(LKey &k) override;
	void OnInit(LDataIt l);
	void OnSave(LDataStoreI *store, LDataIt l);
	void OnItemClick(LListItem *Item, LMouse &m) override;

	void Copy();
	void Paste();

	// D'n'd support
	int WillAccept(LDragFormats &Formats, LPoint Pt, int KeyState) override;
	int OnDrop(LArray<LDragData> &Data, LPoint Pt, int KeyState) override;
};

struct BrowseItem
{
	int Score;
	LString First;
	LString Last;
	LString Email;
	
	BrowseItem(const char *first, const char *last, const char *email, int score)
	{
		Score = score;
		First = first;
		Last = last;
		Email = email;
	}
};

class MailUi :
	public ThingUi,
	public MailContainerIter,
	public MailViewOwner
{
	friend class AddressList;
	friend class Mail;
	friend class ScribeTextPipe;

	LViewI *WorkingDlg = nullptr;

protected:
	int AddMode = MAIL_ADDR_TO;
	int Sx = 0, Sy = 0;
	int CmdAfterResize = 0;
	bool MetaFieldsDirty = false;
	bool HtmlCtrlDirty = false;
	bool TextCtrlDirty = false;
	bool IgnoreShowImgNotify = false;
	int CurrentEditCtrl = -1;
	MissingCapsBar *MissingCaps = nullptr;
	LCapabilityTarget::CapsHash Caps;
	uint64_t autoSaveTs = 0;

	// Commands
	LScriptUi Commands;
		LToolButton *BtnPrev = nullptr;
		LToolButton *BtnNext = nullptr;
		LToolButton *BtnSend = nullptr;
		LToolButton *BtnSave = nullptr;
		LToolButton *BtnSaveClose = nullptr;
		LToolButton *BtnAttach = nullptr;
		LToolButton *BtnReply = nullptr;
		LToolButton *BtnReplyAll = nullptr;
		LToolButton *BtnForward = nullptr;
		LToolButton *BtnBounce = nullptr;

	// Gpg
	class MailUiGpg *GpgUi = nullptr;

	// To:
	LPanel *ToPanel = nullptr;
		LEdit *Entry = nullptr;
		class AddressBrowse *Browse = nullptr;
		LCombo *SetTo = nullptr;
		AddressList *To = nullptr;
		LCombo *Remove = nullptr;
	
	// From
	LPanel *FromPanel = nullptr;
		AddressList *FromList = nullptr;
		LCombo *FromCbo = nullptr;
		LArray<int> FromAccountId;
		// GDropDown *Drop;

	LPanel *ReplyToPanel = nullptr;
		LCheckBox *ReplyToChk = nullptr;
		LCombo *ReplyToCbo = nullptr;
	
	// Subject
	LPanel *SubjectPanel = nullptr;
		LEdit *Subject = nullptr;

	// Calendar panel
	LPanel *CalendarPanel = nullptr;
		LView *CalPanelStatus = nullptr;

	// Tabs
	LTabView *Tab = nullptr;
		LTabPage *TabText = nullptr;
			bool TextLoaded = false;
			LDocView *TextView = nullptr;
		LTabPage *TabHtml = nullptr;
			bool HtmlLoaded = false;
			LDocView *HtmlView = nullptr;
		LTabPage *TabAttachments = nullptr;
			class AttachmentList *Attachments = nullptr;
		LTabPage *TabHeader = nullptr;
			LDocView *Header = nullptr;

	// Methods
	bool SeekMsg(int Delta);

	bool NeedsCapability(const char *Name, const char *Param = NULL) override;
	bool SetDoc(LDocView *v, const char *MimeType) override;
	void OnInstall(LCapabilityTarget::CapsHash *Caps, bool Status) override;
	void OnCloseInstaller() override;
	void SetCmdAfterResize(int Cmd);
	void OnChildrenChanged(LViewI *Wnd, bool Attaching) override;

public:
	MailUi(Mail *item, MailContainer *Container = NULL);
	~MailUi();

	const char *GetClass() override { return "MailUi"; }
	Mail *GetItem();
	void SetItem(Mail *m);
	LDocView *GetDoc(const char *MimeType) override;

	bool SetDirty(bool d, DirtyOptions opts = WithUi) override;
	void OnLoad() override;
	AttachmentList *GetAttachments() override { return Attachments; }
	void SerializeText(bool FromCtrl);
	bool AddRecipient(Contact *c);
	bool AddRecipient(const char *Email, const char *Name);
	bool AddRecipient(AddressDescriptor *Addr) override;
	bool AddCalendarEvent(bool AddPopupReminder);

	int OnNotify(LViewI *Col, const LNotification &n) override;
	void OnSysKey(int a, int b);
	void OnDirty(bool Dirty) override;
	void OnDataEntered();
	void OnSave() override;

	void OnPaint(LSurface *pDC) override;
	void OnPulse() override;
	LMessage::Result OnEvent(LMessage *Msg) override;
	void OnPosChange() override;
	int OnCommand(int Cmd, int Event, OsView Window) override;
	void AttachFile(const char *File);
	int HandleCmd(int Cmd);
	void OnReceiveFiles(LArray<const char*> &Files) override;
	bool OnViewKey(LView *v, LKey &k) override;
	void OnAttachmentsChange();
	void OnChange() override;
	bool IsWorking(int Set = -1);
	bool OnRequestClose(bool OsClose) override;
	bool CallMethod(const char *Name, LScriptArguments &Arg) override;

	// D'n'd
	int WillAccept(LDragFormats &Formats, LPoint Pt, int KeyState) override;
	int OnDrop(LArray<LDragData> &Data, LPoint Pt, int KeyState) override;
};

class AttachmentList : public LList
{
	MailUi *Ui;

public:
	AttachmentList(int id, int x, int y, int cx, int cy, MailUi *ui);
	~AttachmentList();
	void OnItemClick(LListItem *Item, LMouse &m);
	bool OnKey(LKey &k);
};

// this is the list pane that displays the
// contents of a ScribeFolder
class ThingList :
	public LList
{
	friend class Mail;

	ScribeFolder *Container = nullptr;
	Mail *CurrentMail = nullptr;
	int BoldUnread = false;
	ScribeWnd *App = nullptr;

public:
	ThingList(ScribeWnd *wnd);
	~ThingList();

	// True while an M_SCRIBE_ITEM_SELECT event is queued but not yet handled,
	// so bulk selection changes post one event rather than one per item.
	bool SelectEventPending = false;

	const char *GetClass() override { return "ThingList"; }
	LRect &GetClient(bool ClientSpace = true) override;

	bool SetSort(SortParam sort, bool reorderItems = true, bool setMark = true) override;
	void Sort() override;
	int GetSortField()
	{
		return (Container) ? Container->GetSortField() : FIELD_NULL;
	}
	// Field sort is using the 'col' member for the field ID.
	LSortable::SortParam GetFieldSort()
	{
		return Container ? Container->GetFieldSort() : LSortable::SortParam();
	}
	LSortable::SortParam GetSort() override
	{
		return Container ? Container->GetColumnSort() : LSortable::SortParam();
	}
	
	ScribeFolder *GetContainer() { return Container; }
	void SetContainer(ScribeFolder *c) { Container = c; }

	LFont *GetFont() override;
	void OnPaint(LSurface *pDC) override;
	void OnColumnClick(int Col, LMouse &m) override;
	void OnItemClick(LListItem *Item, LMouse &m) override;
	void OnItemSelect(LArray<LListItem*> &Item) override;
	bool OnKey(LKey &k) override;
	void OnColumnDrag(int Col, LMouse &m) override;
	bool OnColumnReindex(LItemColumn *Col, int OldIndex, int NewIndex) override;
	void OnCreate() override;

	List<Thing> PlaceHolders;
	void DeletePlaceHolders();

	// Dnd
	int WillAccept(LDragFormats &Formats, LPoint Pt, int KeyState) override;
	int OnDrop(LArray<LDragData> &Data, LPoint Pt, int KeyState) override;
};

// this is the tree view on the left hand side
// it contains all the ThingContainers
class MailTree : public LTree
{
protected:
	ScribeWnd *App = nullptr;
	LTreeItem *LastHit = nullptr;
	int8 LastWasRoot = -1;

	ThingList *Things() { return App->GetMailList(); }
	int WillAccept(LDragFormats &Formats, LPoint Pt, int KeyState) override;
	int OnDrop(LArray<LDragData> &Data, LPoint Pt, int KeyState) override;

public:
	MailTree(ScribeWnd *app);
	~MailTree();

	const char *GetClass() override { return "MailTree"; }	

	void OnCreate() override;
	void OnCreateSubDirectory(ScribeFolder *Item);
	void OnDelete(ScribeFolder *Item, bool Force);
	void OnProperties(ScribeFolder *Item);
	void OnItemClick(LTreeItem *Item, LMouse &m) override;
	void OnItemSelect(LTreeItem *Item) override;
	LMessage::Result OnEvent(LMessage *Msg) override;
};

//////////////////////////////////////////////////////////////
class FilterUi : public ThingUi
{
protected:
	struct FilterUiPriv *d;
	Filter *Item;

	void OnLoad() override;
	void OnSave() override;
	bool OnViewKey(LView *v, LKey &k) override;
	void ReorderAction(int offset);
	void DeleteAction();

public:
	FilterUi(Filter *item);
	~FilterUi();

	// Data access
	Filter *GetItem() { return Item; }
	LImageList *GetIcons();

	// Events
	int OnNotify(LViewI *Col, const LNotification &n) override;
	LMessage::Result OnEvent(LMessage *Msg) override;
	int OnCommand(int Cmd, int Event, OsView Window) override;
};

///////////////////////////////////////////////////////////////////////////////
extern void LogStrToFile(char *File, char *Str, ...);

class ILog
{
protected:
	LVariant LogFileName;
	int LogFmt;
	LStreamI *Log;
	bool DeleteLog;
	Progress *Info;

	char *EnumFileName(char *File);
	void WriteLog(const char *s, ssize_t l);

public:
	ILog(LStreamI *log);
	~ILog();

	void LogRead(char *Data, ssize_t Len);
	void LogWrite(const char *Data, ssize_t Len);
	void LogError(int ErrorCode, const char *ErrorDescription);
	void LogInfomation(const char *Str);
	bool LogSetVariant(const char *Name, LVariant &v, const char *Array = NULL);
};

class ILogConnection : public ILog, public LSocket
{
public:
	ILogConnection(LStreamI *log) :
		ILog(log)
	{
	}

	~ILogConnection()
	{
	}

	void OnRead(char *Data, ssize_t Len) override
	{
		LogRead(Data, Len);
	}
	void OnWrite(const char *Data, ssize_t Len) override
	{
		LogWrite(Data, Len);
	}
	void OnError(int ErrorCode, const char *ErrorDescription) override
	{
		LogError(ErrorCode, ErrorDescription);
	}
	void OnInformation(const char *Str) override
	{
		LogInfomation(Str);
	}
	bool SetVariant(const char *Name, LVariant &v, const char *Array = NULL) override
	{
		return LogSetVariant(Name, v, Array);
	}
};

class ILogSocks5Connection : public ILog, public LSocks5Socket
{
public:
	ILogSocks5Connection(	char *proxy,
							int port,
							char *username,
							char *password,
							LStreamI *log) :
		ILog(log)
	{
		SetProxy(proxy, port, username, password);
	}

	void OnRead(char *Data, ssize_t Len) override { if (Socks5Connected) LogRead(Data, Len); }
	void OnWrite(const char *Data, ssize_t Len) override { if (Socks5Connected) LogWrite(Data, Len); }
	void OnError(int ErrorCode, const char *ErrorDescription) override { LogError(ErrorCode, ErrorDescription); }
	void OnInformation(const char *Str) override { LogInfomation(Str); }
	bool SetVariant(const char *Name, LVariant &v, const char *Array = NULL) override
	{
		return LogSetVariant(Name, v, Array);
	}
};

///////////////////////////////////////////////////////////////////////////////
#include "ScribeFolderSelect.h"
#include "NewMailDlg.h"
#include "SearchView.h"

//////////////////////////////////////////////////////////////////////
class ScribePanel : public LPanel
{
protected:
	ScribeWnd *App;

public:
	ScribePanel(ScribeWnd *app, const char *name, int size, bool open = true);
	bool Pour(LRegion &r);
};

//////////////////////////////////////////////////////////////////////
// UI
class CreateSubFolderDlg : public LDialog
{
	LEdit		*FolderName = NULL;
	LRadioGroup	*FolderType = NULL;
	int typeIndex = -1; // index into 'types'

public:
	constexpr static Store3ItemTypes types[] = { MAGIC_MAIL, MAGIC_CONTACT, MAGIC_FILTER, MAGIC_CALENDAR, MAGIC_GROUP };
	LString SubName;

	CreateSubFolderDlg(LView *parent, int defaultType = 0, bool *enable = NULL, char *defaultName = NULL);

	int OnNotify(LViewI *Ctrl, const LNotification &n) override;
	Store3ItemTypes getType()
	{
		return	typeIndex >= 0 && typeIndex < CountOf(types) ?
				types[typeIndex] :
				MAGIC_NONE;
	}
};

class LanguageDlg : public LDialog
{
	class LanguageDlgPrivate *d = NULL;

public:
	bool Ok;
	LAutoString Lang;

	LanguageDlg(ScribeWnd *app);
	~LanguageDlg();
	
	int OnNotify(LViewI *c, const LNotification &n) override;
};

class FolderNameDlg : public LDialog
{
	LEdit *Ed;

public:
	char *Name;

	FolderNameDlg(LView *parent, const char *Old = "");
	~FolderNameDlg();

	void OnCreate() override;
	int OnNotify(LViewI *Ctrl, const LNotification &n) override;
};

////////////////////////////////////////////////////////////////////////////////////////////////
class ScribeAccountItem;

class OptionsDlg : public TabDialog, public LXmlTreeUi
{
	friend class ScribeAccountItem;
	friend class AccountItem;

	class OptionsDlgPrivate *d;

	ScribeWnd *App;
	LFontType EditorFont;
	LFontType HtmlFont;
	List<LLanguage> Langs;
	LCombo *UiLang = nullptr;
	int SinkHnd;
	ScribeAccountItem *LastRecord;

	void ReindexAccounts();
	void UpdateDefaultSendAccounts();
	void UpdateFontDescription();
	bool PasswordCtrlValue(int CtrlId, char *Option, bool ToWindow);
	void WriteNativeText(LFile &f, char *t);

public:
	OptionsDlg(ScribeWnd *window);
	~OptionsDlg();

	void OnCreate() override;
	void OnAccountEnable(ScribeAccount *Acc, bool Enable);
	int OnNotify(LViewI *Ctrl, const LNotification &n) override;
	LMessage::Result OnEvent(LMessage *m) override;
};

class ScribeThread : public LThread
{
	ScribeWnd *App;
	int Index;
	
public:
	ScribeThread(ScribeWnd *app, int index);
	int Main();
};

// Security Dialog
class SecurityDlg : public LDialog, public LXmlTreeUi
{
	class SecurityDlgPrivate *d;

public:
	SecurityDlg(ScribeWnd *app);
	~SecurityDlg();

	int OnNotify(LViewI *c, const LNotification &n) override;
};

// Bayesian filtering setup
class BayesDlg : public LDialog, public LXmlTreeUi
{
	class BayesDlgPrivate *d;
	
public:
	BayesDlg(ScribeWnd *app, int tab = 0);
	~BayesDlg();

	int OnNotify(LViewI *c, const LNotification &n) override;
};

////////////////////////////////////////////////////////////////////////////////////
class ScribeBehaviour
{
public:
	static ScribeBehaviour *New(ScribeWnd *app);

	virtual ~ScribeBehaviour() {}

	// Events/Actions
	virtual bool DoWizard()
	{
		return false;
	}
	
	virtual bool SerializeOptions
	(
		LOptionsFile *Opts,
		char *OptsFile,
		bool Write
	)
	{
		return false;
	}
};

////////////////////////////////////////////////////////////////////////////////////
struct SystemFolderInfo
{
	TSystemFolder Type;
	int Id; // UI control ID
	const char *PathOption; // Options key 
	const char *HasOption; // Option key indicating if the folder is enabled
};

extern SystemFolderInfo SystemFolders[];

////////////////////////////////////////////////////////////////////////////////////
ScribeFunc void TraceTime(char *s);
extern void LoadCalendarStringTable();

// Misc
extern void WrapAndQuote(LStream &Out, const char *Quote, int Wrap, const char *Text, const char *Cp = NULL, const char *MimeType = NULL);
extern void RemoveReturns(char *s);
extern bool DecodeUuencodedAttachment(LDataStoreI *Store, LArray<LDataI*> &Files, LStreamI *Out, const char *In);
// extern LDocView *CreateIeControl(int Id);

// Casters...
extern Mail *IsMail(LListItem *Item);
extern Contact *IsContact(LListItem *Item);
extern Thing *CastThing(LDataI *t);

// Folder
extern void Scribe_Repair(ScribeWnd *Parent);

// Scribe windows
extern bool OpenPopView(ScribeWnd *Parent, LArray<ScribeAccount*> &Lst);
extern void OpenFolderProperties(ScribeFolder *Parent, int Tab, std::function<void(bool)> callback);
extern LView *OpenFinder(ScribeWnd *App, ScribeFolder *Folder);

// Import
#include "Imp_Outlook.h"
#include "Imp_Beos.h"
extern void Import_NetscapeContacts(ScribeWnd *Parent);
extern void Import_UnixMBox(ScribeWnd *Parent);
extern void Import_OutlookExpress(ScribeWnd *Parent, bool v5 = true);
extern void Import_EudoraAddressBook(ScribeWnd *App);
extern void Import_MozillaAddressBook(ScribeWnd *App);
extern void Import_MozillaMail(ScribeWnd *App);

extern void Import_OutlookContacts(ScribeWnd *Parent);
extern MailSource *NewOutlookMailSource(ScribeWnd *Parent, ScribeAccount *Account);

// Export
extern void Export_UnixMBox(ScribeWnd *Parent);
extern void ImportCsv(ScribeWnd *App);
extern void ExportCsv(ScribeWnd *App);
extern void ImportEml(ScribeWnd *App);
extern void ExportScribe(ScribeWnd *App, LMailStore *Store);

// DOM stuff
extern void InitStrToDom();
extern void FreeStrToDom();

#endif
