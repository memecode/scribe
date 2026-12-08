#ifndef _SCRIBE_GNUPH_H_
#define _SCRIBE_GNUPH_H_

enum GpgFlags
{
	GPG_HAS_PRIV_KEY = 0x1,
};

struct GpgSigCheckResponse
{
	bool SignatureMatch = false;
	LString Error;
	LString Identity;
	LDateTime TimeStamp;
	LMessage::Param UserValue = 0;
};

struct GpgDecryptResponse
{
	LString Error;
	LAutoStreamI Data;
	LMessage::Param UserValue = 0;
};

class GpgConnector
{
	class GpgConnectorPriv *d;

public:
	static bool IsInstalled();
	#ifdef _DEBUG
	static bool TestPendingJobs();
	static bool TestJobGeneration();
	#endif

	GpgConnector();
	~GpgConnector();

	struct KeyInfo
	{
		// One or more of GpgFlags
		int flags;
		LString keyId;
		LString type;
		LString name;
		LString email;

		// Makes a full copy of the object, particularly so that it can be 
		// passed across thread boundaries.
		KeyInfo &Copy(const KeyInfo &in)
		{
			email = in.email.Get();
			name  = in.name.Get();
			keyId = in.keyId.Get();
			type  = in.type.Get();
			flags = in.flags;
			return *this;
		}
	};

	/// This will respond by sending the target a M_GNUPG_KEY_INFO message
	bool GetKeyInfo(LViewI *Target, LString::Array &Emails);

	/// This will respond by sending the target a M_GNUPG_SIG_CHECK message	
	bool CheckSignature(LViewI *Target, LAutoStreamI Rfc822Msg, LMessage::Param UserVal);
	
	/// This will respond by sending the target a M_GNUPG_DECRYPT message
	bool Decrypt(LViewI *Target, LAutoStreamI Data, LMessage::Param UserVal);
};

class MailUiGpg : public LView
{
	struct MailUiGpgPriv *d;

	bool ReadFile(LArray<char> &Data, const char *Path);
	
public:
	MailUiGpg(ScribeWnd *App, MailUi *Ui, const char *ColX1, const char *ColX2, bool WritingEmail);
	~MailUiGpg();
	
	const char *GetClass() override { return "MailUiGpg"; }

	// Actions
	void SignEncrypt(bool uSign, bool uEncrypt, bool uAttachPublicKey, std::function<void(int)> callback);
	void Decrypt(std::function<void(int)> callback);
	LString GetPublicKey(const char *Email);
	
	// Mail Events
	void OnRecipientChange();
	
	// View Events
	bool Pour(LRegion &r) override;
	void OnPaint(LSurface *pDC) override;
	void OnCreate() override;
	int OnNotify(LViewI *Ctrl, const LNotification &n) override;
	void DoCommand(int Cmd, std::function<void(int)> callback);
	LMessage::Result OnEvent(LMessage *Msg) override;

	int OnCommand(int Cmd, int Event, OsView Wnd) override
	{
		LAssert(!"Call DoCommand...");
		return 0;
	}
};

#endif
