#ifndef _COLOUR_SELECT_ITEM_H_
#define _COLOUR_SELECT_ITEM_H_

class ColourSelectItem : public LView
{
	LString label;
	LAutoPtr<LDisplayString> ds;
	uint64_t colour;
	int baseMenuId = 0;
	LFont smallerFnt;

	struct Btn {
		bool vis = false;
		LRect rc;
		LAutoPtr<LDisplayString> ds;
		
		void set(LFont &fnt, const char *name)
		{
			if (!ds)
				ds.Reset(new LDisplayString(&fnt, name));
			if (ds)
				rc.ZOff(ds->X()+7/*padding*/, ds->Y());
		}
		
		void paint(LSurface *pDC, int &x, int y, bool down, bool enabled)
		{
			if (!vis)
				return;
				
			x -= rc.X();
			rc.Offset(x - rc.x1, y - rc.y1);
			x -= LTableLayout::CellSpacing;

			if (LApp::SkinEngine)
			{
				LApp::SkinEngine->DrawBtn(pDC, rc, LColour(L_HIGH), down, enabled);
			}

			if (ds)
			{
				if (auto fnt = ds->GetFont())
				{
					fnt->Colour(L_TEXT, L_HIGH);
					fnt->Transparent(true);
					ds->Draw(pDC, rc.x1 + (rc.X() - ds->X()) / 2, rc.y1 + (rc.Y() - ds->Y()) / 2 + 1);
				}
			}
		}
		
	}	all, none;

	struct Cell 
	{
		LRect rect;
		uint64_t colour;
	};
	LArray<Cell> cells;

public:
	constexpr static int padPx = 2;
	constexpr static int cellPx = 16;

	ColourSelectItem(const char *Label, uint64_t Colour, int BaseMenuId, bool AllBtn, bool NoneBtn)
		: colour(Colour)
		, baseMenuId(BaseMenuId)
	{
		label = LString(Label) + ":";

		all.vis = AllBtn;
		none.vis = NoneBtn;

		LFontType type;
		type.GetSystemFont("Small");
		smallerFnt.Create(&type);

		SetId(0);
	}

	bool OnLayout(LViewLayoutInfo &Inf) override
	{
		auto fnt = GetFont();
		if (!ds)
			ds.Reset(new LDisplayString(fnt, label));

		if (all.vis && !all.ds)
			all.set(smallerFnt, LLoadString(IDS_ALL));
		if (none.vis && !none.ds)
			none.set(smallerFnt, LLoadString(IDS_NONE));

		int cellSz = cellPx + padPx * 2;
		int cells = CountOf(MarkColours32);
		if (Inf.Width.Min == 0)
		{
			LCss::Len padLeft("1.8em");
			int indent = padLeft.ToPx(0, fnt) + 6;
			
			int btnTxt = ds->X();
			if (all.ds)
				btnTxt += LTableLayout::CellSpacing + all.rc.X();
			if (none.ds)
				btnTxt += LTableLayout::CellSpacing + none.rc.X();
				
			Inf.Width.Min = indent + MAX(btnTxt, cellSz * cells);
			Inf.Width.Max = -1;
		}
		else
		{
			int y = ds->Y() + 4 + cellSz;
			Inf.Height.Min = y;
			Inf.Height.Max = y;
		}
		
		return true;
	
	}

	void OnPaint(LSurface *pDC) override
	{
		pDC->Colour(L_MENU_BACKGROUND);
		pDC->Rectangle();

		auto fnt = GetFont();
		fnt->Colour(L_MENU_TEXT, L_MENU_BACKGROUND);
		fnt->Transparent(false);

		LCss::Len padLeft("1.8em");
		int x = padLeft.ToPx(X(), fnt);
		int y = padPx;
		ds->Draw(pDC, x, y);

		int cellsX = x + 6; // indent the colours a little
		int lastCellX2 = cellsX + (CountOf(MarkColours32) - 1) * (cellPx + padPx * 2) + cellPx - 1;
		auto client = GetClient();
		
		int x2 = client.x2;
		none.paint(pDC, x2, y, false, Enabled());
		all.paint(pDC, x2, y, false, Enabled());
		
		y += padPx + ds->Y();		

		x = cellsX;
		LRect r(x, y, x + cellPx - 1, y + cellPx - 1);
		cells.Length(0);
		for (int i=0; i<CountOf(MarkColours32); i++)
		{
			auto &c = cells.New();
			c.rect = r;
			c.colour = MarkColours32[i];

			pDC->Colour(MarkColours32[i], 32);
			pDC->Rectangle(&c.rect);

			auto isSel = c.colour == colour;
			if (isSel)
			{
				LRect sel = c.rect;
				sel.Inset(-2, -2);
				pDC->Colour(L_LOW);
				pDC->Box(&sel);
			}

			r.Offset(cellPx + padPx * 2, 0);			
		}
	}

	void OnMouseClick(LMouse &m) override
	{
		// The menu reads our Id on mouse up: a cell's menu id activates it, 0 keeps the menu open.
		SetId(0);
		for (int i=0; i<cells.Length(); i++)
		{
			auto &c = cells[i];
			if (c.rect.Overlap(m))
			{
				colour = c.colour;
				SetId(baseMenuId + i);
				break;
			}
		}

		bool select = baseMenuId == IDM_MARK_SELECT_BASE;
		if (all.vis && all.rc.Overlap(m))
			SetId(select ? IDM_SELECT_ALL : IDM_MARK_ALL);
		else if (none.vis && none.rc.Overlap(m))
			SetId(select ? IDM_SELECT_NONE : IDM_UNMARK);
	}
};

#endif
