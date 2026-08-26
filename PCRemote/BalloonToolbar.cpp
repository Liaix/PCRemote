#include "stdafx.h"
#include "BalloonToolbar.h"

#include "DuiAnimation.h"
#include "DuiPaintAA.h"
#include "DuiResMgr.h"
#include "DuiNotify.h"

#include <algorithm>

using namespace balloonwjui;

namespace
{
	const int kToolCount = 15;

	LPCTSTR const kToolCaptions[kToolCount] =
	{
		_T("系统信息"), _T("文件管理"), _T("下载管理"), _T("桌面协助"),
		_T("远程终端"), _T("键盘记录"), _T("进程管理"), _T("窗口管理"),
		_T("注册表管理"), _T("服务管理"), _T("音频监控"), _T("视频监控"),
		_T("参数设置"), _T("生成服务端"), _T("后台屏幕")
	};

	COLORREF const kToolColors[kToolCount] =
	{
		RGB(25, 181, 173), RGB(91, 145, 222), RGB(43, 112, 188), RGB(33, 139, 190),
		RGB(236, 68, 76), RGB(58, 157, 87), RGB(39, 145, 209), RGB(37, 121, 112),
		RGB(29, 151, 184), RGB(50, 133, 217), RGB(42, 142, 220), RGB(26, 175, 188),
		RGB(64, 154, 77), RGB(55, 127, 202), RGB(116, 83, 186)
	};

	double Clamp01(double value)
	{
		return value < 0.0 ? 0.0 : (value > 1.0 ? 1.0 : value);
	}

	double EaseOutCubicLocal(double value)
	{
		const double inverse = 1.0 - value;
		return 1.0 - inverse * inverse * inverse;
	}

	COLORREF BlendColor(COLORREF from, COLORREF to, double progress)
	{
		progress = Clamp01(progress);
		const int r = static_cast<int>(GetRValue(from) + (GetRValue(to) - GetRValue(from)) * progress);
		const int g = static_cast<int>(GetGValue(from) + (GetGValue(to) - GetGValue(from)) * progress);
		const int b = static_cast<int>(GetBValue(from) + (GetBValue(to) - GetBValue(from)) * progress);
		return RGB(r, g, b);
	}

	void FillRoundedRect(HDC hdc, const RECT& rect, COLORREF color, int radius)
	{
		HRGN region = ::CreateRoundRectRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1,
			radius * 2, radius * 2);
		HBRUSH brush = ::CreateSolidBrush(color);
		::FillRgn(hdc, region, brush);
		::DeleteObject(brush);
		::DeleteObject(region);
	}

	void DrawGlyph(HDC hdc, int index, const RECT& rect)
	{
		const COLORREF white = RGB(255, 255, 255);
		const int left = rect.left;
		const int top = rect.top;
		const int right = rect.right;
		const int bottom = rect.bottom;
		const int midX = (left + right) / 2;
		const int midY = (top + bottom) / 2;

		switch (index)
		{
		case 0:
			DuiAA::DrawLine(hdc, left + 7, top + 8, right - 7, bottom - 8, white, 3.0f);
			DuiAA::DrawLine(hdc, right - 7, top + 8, left + 7, bottom - 8, white, 3.0f);
			break;
		case 1:
			DuiAA::DrawLine(hdc, left + 7, top + 12, midX, top + 12, white, 2.5f);
			DuiAA::DrawLine(hdc, midX, top + 12, midX + 4, top + 17, white, 2.5f);
			DuiAA::DrawLine(hdc, midX + 4, top + 17, right - 7, top + 17, white, 2.5f);
			DuiAA::DrawLine(hdc, right - 7, top + 17, right - 7, bottom - 8, white, 2.5f);
			DuiAA::DrawLine(hdc, right - 7, bottom - 8, left + 7, bottom - 8, white, 2.5f);
			DuiAA::DrawLine(hdc, left + 7, bottom - 8, left + 7, top + 12, white, 2.5f);
			break;
		case 2:
		case 6:
		case 7:
			DuiAA::DrawLine(hdc, left + 6, bottom - 10, left + 14, midY + 2, white, 2.5f);
			DuiAA::DrawLine(hdc, left + 14, midY + 2, midX - 2, midY + 7, white, 2.5f);
			DuiAA::DrawLine(hdc, midX - 2, midY + 7, midX + 5, top + 9, white, 2.5f);
			DuiAA::DrawLine(hdc, midX + 5, top + 9, right - 6, midY - 1, white, 2.5f);
			break;
		case 3:
			DuiAA::DrawLine(hdc, left + 6, top + 7, right - 6, top + 7, white, 2.0f);
			DuiAA::DrawLine(hdc, right - 6, top + 7, right - 6, bottom - 11, white, 2.0f);
			DuiAA::DrawLine(hdc, right - 6, bottom - 11, left + 6, bottom - 11, white, 2.0f);
			DuiAA::DrawLine(hdc, left + 6, bottom - 11, left + 6, top + 7, white, 2.0f);
			DuiAA::DrawLine(hdc, midX, bottom - 11, midX, bottom - 6, white, 2.0f);
			DuiAA::DrawLine(hdc, midX - 8, bottom - 6, midX + 8, bottom - 6, white, 2.0f);
			break;
		case 4:
			DuiAA::DrawLine(hdc, midX, top + 7, midX, bottom - 10, white, 3.0f);
			DuiAA::DrawLine(hdc, midX - 8, midY + 2, midX, bottom - 10, white, 3.0f);
			DuiAA::DrawLine(hdc, midX, bottom - 10, midX + 8, midY + 2, white, 3.0f);
			break;
		case 5:
			for (int row = 0; row < 3; ++row)
				DuiAA::DrawLine(hdc, left + 7, top + 10 + row * 8, right - 7, top + 10 + row * 8, white, 2.0f);
			break;
		case 8:
			for (int row = 0; row < 2; ++row)
			{
				for (int col = 0; col < 2; ++col)
				{
					RECT cell = { left + 7 + col * 14, top + 8 + row * 14,
						left + 17 + col * 14, top + 18 + row * 14 };
					HBRUSH brush = ::CreateSolidBrush(white);
					::FrameRect(hdc, &cell, brush);
					::DeleteObject(brush);
				}
			}
			break;
		case 9:
			DuiAA::FillEllipse(hdc, RECT{ left + 7, top + 7, right - 7, bottom - 7 }, white);
			DuiAA::FillEllipse(hdc, RECT{ midX - 5, midY - 5, midX + 5, midY + 5 }, kToolColors[index]);
			break;
		case 10:
			DuiAA::DrawLine(hdc, midX, top + 8, midX, bottom - 14, white, 3.0f);
			DuiAA::FillEllipse(hdc, RECT{ midX - 2, bottom - 10, midX + 3, bottom - 5 }, white);
			break;
		case 11:
			DuiAA::FillEllipse(hdc, RECT{ left + 7, top + 9, midX + 4, bottom - 8 }, white);
			{
				POINT camera[3] = { { midX + 3, midY - 5 }, { right - 6, top + 12 }, { right - 6, bottom - 10 } };
				DuiAA::FillPolygon(hdc, camera, 3, white);
			}
			break;
		case 12:
			DuiAA::DrawLine(hdc, left + 9, midY, midX - 2, bottom - 11, white, 3.0f);
			DuiAA::DrawLine(hdc, midX - 2, bottom - 11, right - 8, top + 11, white, 3.0f);
			break;
		default:
			DuiAA::FillEllipse(hdc, RECT{ left + 6, top + 7, midX + 2, midY + 4 }, white);
			DuiAA::FillEllipse(hdc, RECT{ midX - 1, top + 10, right - 5, midY + 7 }, white);
			DuiAA::DrawLine(hdc, left + 7, bottom - 8, left + 10, midY + 7, white, 2.0f);
			DuiAA::DrawLine(hdc, left + 10, midY + 7, right - 7, midY + 7, white, 2.0f);
			DuiAA::DrawLine(hdc, right - 7, midY + 7, right - 5, bottom - 8, white, 2.0f);
			break;
		}
	}
}

class CAnimatedToolButton : public DuiControl
{
public:
	CAnimatedToolButton(CAnimatedToolbar* owner, int index)
		: m_owner(owner), m_index(index), m_hoverProgress(0.0), m_pulseProgress(0.0),
		  m_pressed(false), m_hoverGeneration(0), m_pulseGeneration(0)
	{
		SetCtrlId(2000 + index);
		SetTabStop(true);
	}

	void OnPaint(HDC hdc, const RECT&) override
	{
		const double reveal = m_owner ? m_owner->GetButtonReveal(m_index) : 1.0;
		const int yOffset = static_cast<int>((1.0 - reveal) * 13.0);
		RECT background = m_rcItem;
		::InflateRect(&background, -2, -2);

		if (m_hoverProgress > 0.01 || m_pressed || m_pulseProgress > 0.01)
		{
			const double pulseGlow = m_pulseProgress * 0.75;
			const double glow = m_hoverProgress > pulseGlow ? m_hoverProgress : pulseGlow;
			COLORREF backgroundColor = BlendColor(RGB(247, 249, 252), RGB(218, 234, 250), glow);
			if (m_pressed)
				backgroundColor = RGB(202, 224, 246);
			FillRoundedRect(hdc, background, backgroundColor, 6);
		}

		int iconSize = m_pressed ? 37 : 40;
		const int centerX = (m_rcItem.left + m_rcItem.right) / 2;
		RECT iconRect = { centerX - iconSize / 2, m_rcItem.top + 4 + yOffset,
			centerX - iconSize / 2 + iconSize, m_rcItem.top + 4 + yOffset + iconSize };
		const COLORREF iconColor = BlendColor(RGB(232, 238, 244), kToolColors[m_index], reveal);
		FillRoundedRect(hdc, iconRect, iconColor, 6);
		DrawGlyph(hdc, m_index, iconRect);

		RECT textRect = { m_rcItem.left, m_rcItem.top + 49 + yOffset, m_rcItem.right, m_rcItem.bottom - 1 };
		HFONT oldFont = static_cast<HFONT>(::SelectObject(hdc, DuiResMgr::Inst().GetDefaultFont()));
		const int oldBk = ::SetBkMode(hdc, TRANSPARENT);
		const COLORREF oldText = ::SetTextColor(hdc, BlendColor(RGB(190, 198, 208), RGB(18, 26, 36), reveal));
		::DrawText(hdc, kToolCaptions[m_index], -1, &textRect,
			DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		::SetTextColor(hdc, oldText);
		::SetBkMode(hdc, oldBk);
		::SelectObject(hdc, oldFont);
	}

	bool OnMouseEnter() override
	{
		StartHoverAnimation(1.0);
		return true;
	}

	bool OnMouseLeave() override
	{
		m_pressed = false;
		ReleaseCapture();
		StartHoverAnimation(0.0);
		return true;
	}

	bool OnLButtonDown(POINT, UINT) override
	{
		m_pressed = true;
		Capture();
		Invalidate();
		return true;
	}

	bool OnLButtonUp(POINT point, UINT) override
	{
		const bool clicked = m_pressed && ::PtInRect(&m_rcItem, point);
		m_pressed = false;
		ReleaseCapture();
		Invalidate();
		if (clicked)
		{
			StartPulseAnimation();
			NotifyParent(DUIN_CLICK, 0);
		}
		return true;
	}

	bool OnSetCursor(POINT) override
	{
		::SetCursor(::LoadCursor(NULL, IDC_HAND));
		return true;
	}

private:
	void StartHoverAnimation(double target)
	{
		const int generation = ++m_hoverGeneration;
		std::unique_ptr<DuiDoubleAnim> animation(new DuiDoubleAnim(
			150, m_hoverProgress, target,
			[this, generation](double value)
			{
				if (generation == m_hoverGeneration)
				{
					m_hoverProgress = value;
					Invalidate();
				}
			}));
		animation->SetEasing(&EaseOutCubicLocal);
		DuiAnimMgr::Inst().Add(std::move(animation));
	}

	void StartPulseAnimation()
	{
		m_pulseProgress = 1.0;
		const int generation = ++m_pulseGeneration;
		std::unique_ptr<DuiDoubleAnim> animation(new DuiDoubleAnim(
			280, 1.0, 0.0,
			[this, generation](double value)
			{
				if (generation == m_pulseGeneration)
				{
					m_pulseProgress = value;
					Invalidate();
				}
			}));
		animation->SetEasing(&EaseOutCubicLocal);
		DuiAnimMgr::Inst().Add(std::move(animation));
	}

private:
	CAnimatedToolbar* m_owner;
	int m_index;
	double m_hoverProgress;
	double m_pulseProgress;
	bool m_pressed;
	int m_hoverGeneration;
	int m_pulseGeneration;
};

CAnimatedToolbar::CAnimatedToolbar()
	: m_introProgress(0.0)
{
	for (int i = 0; i < kToolCount; ++i)
		AddChild(std::unique_ptr<DuiControl>(new CAnimatedToolButton(this, i)));
}

void CAnimatedToolbar::Layout(const RECT& rcAvail)
{
	m_rcItem = rcAvail;
	int x = 3;
	const int gaps = 14;
	const int available = (std::max)(kToolCount * 54,
		static_cast<int>(rcAvail.right - rcAvail.left) - 6 - gaps -
		(kToolCount - 1));
	const int buttonWidth = (std::min)(65, available / kToolCount);
	for (int i = 0; i < static_cast<int>(m_children.size()); ++i)
	{
		if (i == 5 || i == 12)
			x += 7;
		RECT childRect = { x, rcAvail.top + 1, x + buttonWidth,
			rcAvail.bottom - 1 };
		m_children[i]->SetRect(childRect);
		x += buttonWidth + 1;
	}
}

void CAnimatedToolbar::OnPaint(HDC hdc, const RECT& rcDirty)
{
	HBRUSH background = ::CreateSolidBrush(RGB(247, 249, 252));
	::FillRect(hdc, &m_rcItem, background);
	::DeleteObject(background);
	HPEN line = ::CreatePen(PS_SOLID, 1, RGB(213, 220, 229));
	HPEN oldLine = static_cast<HPEN>(::SelectObject(hdc, line));
	::MoveToEx(hdc, m_rcItem.left, m_rcItem.bottom - 1, NULL);
	::LineTo(hdc, m_rcItem.right, m_rcItem.bottom - 1);
	::SelectObject(hdc, oldLine);
	::DeleteObject(line);
	DuiControl::OnPaint(hdc, rcDirty);
}

void CAnimatedToolbar::SetIntroProgress(double progress)
{
	m_introProgress = Clamp01(progress);
	Invalidate();
}

double CAnimatedToolbar::GetButtonReveal(int index) const
{
	const double stagger = index * 0.035;
	return Clamp01((m_introProgress - stagger) / (1.0 - stagger));
}

LPCTSTR GetPcRemoteToolCaption(int index)
{
	return (index >= 0 && index < kToolCount) ? kToolCaptions[index] : _T("");
}
