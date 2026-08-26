#pragma once

#include "DuiControl.h"

class CAnimatedToolButton;

class CAnimatedToolbar : public balloonwjui::DuiControl
{
public:
	CAnimatedToolbar();

	void Layout(const RECT& rcAvail) override;
	void OnPaint(HDC hdc, const RECT& rcDirty) override;

	void SetIntroProgress(double progress);
	double GetButtonReveal(int index) const;

private:
	double m_introProgress;
};

LPCTSTR GetPcRemoteToolCaption(int index);

