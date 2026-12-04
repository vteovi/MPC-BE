/*
 * (C) 2026 see Authors.txt
 *
 * This file is part of MPC-BE.
 *
 * MPC-BE is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * MPC-BE is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#pragma once

#include "ExtLib/ui/CmdUI/CmdUI.h"
#include "SubtitleSearch.h"

struct CSubSearchTask;

class CSubtitleSearchDlg : public CCmdUIDialog
{
	DECLARE_DYNAMIC(CSubtitleSearchDlg)

public:
	// 'videoPath'  - path of the currently played file, empty if unknown (network stream)
	// 'bLocalFile' - true if 'videoPath' points to a readable local file
	// 'durationMs' - duration of the video in milliseconds, 0 if unknown
	CSubtitleSearchDlg(const CStringW& videoPath, bool bLocalFile, UINT64 durationMs, CWnd* pParent = nullptr);
	virtual ~CSubtitleSearchDlg();

	enum { IDD = IDD_SUBTITLE_SEARCH };

	// full path of the downloaded subtitle, valid after DoModal() returned IDOK
	const CStringW& GetSavedPath() const { return m_savedPath; }

protected:
	virtual void DoDataExchange(CDataExchange* pDX);
	virtual BOOL OnInitDialog();
	virtual void OnOK();
	virtual void OnCancel();

	DECLARE_MESSAGE_MAP()

	afx_msg void OnDestroy();
	afx_msg void OnBnClickedSearch();
	afx_msg void OnTimer(UINT_PTR nIDEvent);
	afx_msg void OnLvnItemActivateResults(NMHDR* pNMHDR, LRESULT* pResult);
	afx_msg void OnUpdateOk(CCmdUI* pCmdUI);
	afx_msg void OnCbnSelchangeSource();

private:
	void StartSearch();
	void StopSearch();
	void PollSearch();
	void DownloadSelected();
	void FillResultsList();
	void UpdateResultColumns();
	void UpdateStatus(const CStringW& text);
	void SetBusy(bool bBusy);
	CStringW GetTargetPath(const SubSearch::CSubResult& item) const;
	int GetSelectedIndex();
	SubSearch::CProvider GetSelectedProvider() const;

	CListCtrl m_listResults;
	CEdit     m_editQuery;
	CComboBox m_comboSource;
	CComboBox m_comboLang;
	CButton   m_btnSearch;

	CStringW m_videoPath;
	CStringW m_query;
	bool     m_bLocalFile = false;
	bool     m_bBusy      = false;
	UINT64   m_durationMs = 0;
	CStringW m_savedPath;

	SubSearch::CProvider m_provider = SubSearch::CProvider::Xunlei;
	std::vector<SubSearch::CSubResult> m_results;

	CSubSearchTask* m_pTask = nullptr;
};
