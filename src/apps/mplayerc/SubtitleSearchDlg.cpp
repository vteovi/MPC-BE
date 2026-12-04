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

#include "stdafx.h"
#include <process.h>
#include <shlwapi.h>
#include "SubtitleSearchDlg.h"
#include "AppSettings.h"
#include "DSUtil/FileHandle.h"
#include "controls/DarkTheme.h"

#define SUBSEARCH_TIMER_ID 1

// Search job shared between the dialog and its worker thread.
// The object keeps itself alive through 'refs': one reference for the dialog,
// one for the thread. That way the dialog can be closed at any time while the
// search is still running - the thread finishes on its own and frees the job.
struct CSubSearchTask
{
	CCritSec cs;

	SubSearch::CProvider provider = SubSearch::CProvider::Xunlei;
	CStringW query;
	CStringW videoPath;
	CStringW langId;
	bool     bLocalFile = false;
	UINT64   durationMs = 0;

	std::vector<SubSearch::CSubResult> results;
	CStringW errorMessage;
	bool     finished = false;

	LONG refs = 2;

	static void Release(CSubSearchTask* task)
	{
		if (InterlockedDecrement(&task->refs) == 0) {
			delete task;
		}
	}
};

static unsigned __stdcall SearchThreadProc(void* pParam)
{
	CSubSearchTask* task = static_cast<CSubSearchTask*>(pParam);

	CStringW hash;
	UINT64 fileSize = 0;
	if (task->provider == SubSearch::CProvider::OpenSubtitles && task->bLocalFile) {
		hash = SubSearch::ComputeFileHash(task->videoPath, fileSize);
	}

	std::vector<SubSearch::CSubResult> results;
	CStringW errorMessage;
	const bool searched = SubSearch::Search(task->provider, task->query, hash, fileSize, task->langId, task->durationMs, results, errorMessage);

	{
		CAutoLock lock(&task->cs);
		if (searched) {
			task->results = std::move(results);
		}
		task->errorMessage = errorMessage;
		task->finished = true;
	}

	CSubSearchTask::Release(task);

	return 0;
}

static bool WriteFileData(const CStringW& path, const std::vector<BYTE>& data)
{
	const HANDLE hFile = CreateFileW(path,
									 GENERIC_WRITE,
									 0,
									 nullptr,
									 CREATE_ALWAYS,
									 FILE_ATTRIBUTE_NORMAL,
									 nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		return false;
	}

	DWORD dwWritten = 0;
	const bool ok = WriteFile(hFile, data.data(), (DWORD)data.size(), &dwWritten, nullptr) != FALSE
					&& dwWritten == (DWORD)data.size();

	CloseHandle(hFile);

	return ok;
}

// 9486700 ms -> "2:38:07", 95000 ms -> "1:35"
static CStringW FormatSubtitleDuration(UINT64 durationMs)
{
	if (!durationMs) {
		return CStringW();
	}

	const UINT64 totalSec = durationMs / 1000;
	const UINT64 sec = totalSec % 60;
	const UINT64 min = (totalSec / 60) % 60;
	const UINT64 hour = totalSec / 3600;

	CStringW str;
	if (hour) {
		str.Format(L"%I64u:%02I64u:%02I64u", hour, min, sec);
	} else {
		str.Format(L"%I64u:%02I64u", min, sec);
	}

	return str;
}

IMPLEMENT_DYNAMIC(CSubtitleSearchDlg, CCmdUIDialog)

CSubtitleSearchDlg::CSubtitleSearchDlg(const CStringW& videoPath, bool bLocalFile, UINT64 durationMs, CWnd* pParent/* = nullptr*/)
	: CCmdUIDialog(CSubtitleSearchDlg::IDD, pParent)
	, m_videoPath(videoPath)
	, m_bLocalFile(bLocalFile)
	, m_durationMs(durationMs)
{
}

CSubtitleSearchDlg::~CSubtitleSearchDlg()
{
	StopSearch();
}

void CSubtitleSearchDlg::DoDataExchange(CDataExchange* pDX)
{
	__super::DoDataExchange(pDX);
	DDX_Control(pDX, IDC_LIST_SUB_RESULTS, m_listResults);
	DDX_Control(pDX, IDC_EDIT_SUB_QUERY, m_editQuery);
	DDX_Control(pDX, IDC_COMBO_SUB_SOURCE, m_comboSource);
	DDX_Control(pDX, IDC_COMBO_SUB_LANG, m_comboLang);
	DDX_Control(pDX, IDC_BUTTON_SUB_SEARCH, m_btnSearch);
	DDX_Text(pDX, IDC_EDIT_SUB_QUERY, m_query);
}

BOOL CSubtitleSearchDlg::OnInitDialog()
{
	__super::OnInitDialog();

	CAppSettings& s = AfxGetAppSettings();

	// localized texts
	::SetDlgItemTextW(GetSafeHwnd(), IDC_STATIC_SUB_MOVIE, ResStr(IDS_SUBSEARCH_LABEL_MOVIE));
	::SetDlgItemTextW(GetSafeHwnd(), IDC_STATIC_SUB_SOURCE, ResStr(IDS_SUBSEARCH_LABEL_SOURCE));
	::SetDlgItemTextW(GetSafeHwnd(), IDC_STATIC_SUB_LANG, ResStr(IDS_SUBSEARCH_LABEL_LANG));
	::SetDlgItemTextW(GetSafeHwnd(), IDC_BUTTON_SUB_SEARCH, ResStr(IDS_SUBSEARCH_BTN_SEARCH));
	::SetDlgItemTextW(GetSafeHwnd(), IDOK, ResStr(IDS_SUBSEARCH_BTN_DOWNLOAD));
	::SetDlgItemTextW(GetSafeHwnd(), IDCANCEL, ResStr(IDS_SUBSEARCH_BTN_CLOSE));
	::SetWindowTextW(GetSafeHwnd(), ResStr(IDS_DOWNLOAD_SUBS));

	// subtitle sources, the Xunlei subtitle library is the first and default one
	int providerSel = 0;
	{
		int providerIndex = 0;
		for (const SubSearch::CProviderInfo* info = SubSearch::GetProviders(); info->name; info++, providerIndex++) {
			m_comboSource.AddString(info->name);
		}

		m_provider = SubSearch::GetProviderFromKey(s.strSubSearchProvider);

		providerIndex = 0;
		for (const SubSearch::CProviderInfo* info = SubSearch::GetProviders(); info->name; info++, providerIndex++) {
			if (info->id == m_provider) {
				providerSel = providerIndex;
			}
		}
	}
	m_comboSource.SetCurSel(providerSel);
	s.strSubSearchProvider = SubSearch::GetProviderInfo(m_provider).key;

	// languages
	int langSel = 0;
	int langCount = 0;
	for (const SubSearch::CLangEntry* lang = SubSearch::GetLanguages(); lang->name; lang++, langCount++) {
		m_comboLang.AddString(lang->name);
		if (!s.strSubSearchLanguage.IsEmpty() && s.strSubSearchLanguage == lang->id) {
			langSel = langCount;
		}
	}
	if (s.strSubSearchLanguage.IsEmpty() && PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE) {
		langSel = 1; // Chinese (simplified)
	}
	m_comboLang.SetCurSel(langSel);

	// results list
	m_listResults.SetExtendedStyle(m_listResults.GetExtendedStyle() | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);

	UpdateResultColumns();

	if (!m_videoPath.IsEmpty()) {
		m_query = SubSearch::MakeQueryFromFileName(m_videoPath);
		UpdateData(FALSE);
	}

	UpdateStatus(ResStr(IDS_SUBSEARCH_HINT));

	DarkTheme::ThemeDialog(GetSafeHwnd());

	if (!m_videoPath.IsEmpty()) {
		m_editQuery.SetFocus();
		if (m_query.IsEmpty()) {
			m_comboLang.SetFocus();
		}
		StartSearch();
	} else {
		m_editQuery.SetFocus();
	}

	return FALSE;
}

void CSubtitleSearchDlg::OnOK()
{
	// Enter in the movie name/source/language fields starts a new search
	const HWND hFocus = ::GetFocus();
	if (hFocus == m_editQuery.GetSafeHwnd() || hFocus == m_comboSource.GetSafeHwnd() || hFocus == m_comboLang.GetSafeHwnd()) {
		StartSearch();
		return;
	}

	DownloadSelected();
}

void CSubtitleSearchDlg::OnCancel()
{
	StopSearch();
	__super::OnCancel();
}

void CSubtitleSearchDlg::OnDestroy()
{
	StopSearch();
	__super::OnDestroy();
}

BEGIN_MESSAGE_MAP(CSubtitleSearchDlg, CCmdUIDialog)
	ON_BN_CLICKED(IDC_BUTTON_SUB_SEARCH, OnBnClickedSearch)
	ON_CBN_SELCHANGE(IDC_COMBO_SUB_SOURCE, OnCbnSelchangeSource)
	ON_WM_DESTROY()
	ON_WM_TIMER()
	ON_NOTIFY(LVN_ITEMACTIVATE, IDC_LIST_SUB_RESULTS, OnLvnItemActivateResults)
	ON_UPDATE_COMMAND_UI(IDOK, OnUpdateOk)
END_MESSAGE_MAP()

void CSubtitleSearchDlg::OnBnClickedSearch()
{
	StartSearch();
}

void CSubtitleSearchDlg::OnTimer(UINT_PTR nIDEvent)
{
	if (nIDEvent == SUBSEARCH_TIMER_ID) {
		PollSearch();
		return;
	}

	__super::OnTimer(nIDEvent);
}

void CSubtitleSearchDlg::OnLvnItemActivateResults(NMHDR* pNMHDR, LRESULT* pResult)
{
	DownloadSelected();

	*pResult = 0;
}

void CSubtitleSearchDlg::OnUpdateOk(CCmdUI* pCmdUI)
{
	pCmdUI->Enable(!m_bBusy && GetSelectedIndex() >= 0);
}

void CSubtitleSearchDlg::StartSearch()
{
	if (m_bBusy) {
		return;
	}

	UpdateData(TRUE); // reads the movie name from the edit box

	CStringW query = m_query;
	query.Trim();

	if (query.IsEmpty() && !m_bLocalFile) {
		UpdateStatus(ResStr(IDS_SUBSEARCH_EMPTYQUERY));
		return;
	}

	const int langSel = std::max(0, m_comboLang.GetCurSel());
	const SubSearch::CLangEntry* lang = SubSearch::GetLanguages() + langSel;
	if (lang->id) {
		AfxGetAppSettings().strSubSearchLanguage = lang->id;
	}

	const SubSearch::CProvider provider = GetSelectedProvider();
	m_provider = provider;
	AfxGetAppSettings().strSubSearchProvider = SubSearch::GetProviderInfo(provider).key;

	StopSearch();

	m_results.clear();
	m_listResults.DeleteAllItems();

	auto* task = new CSubSearchTask();
	task->provider   = provider;
	task->query      = query;
	task->videoPath  = m_videoPath;
	task->langId     = lang->id ? lang->id : L"all";
	task->bLocalFile = m_bLocalFile;
	task->durationMs = m_durationMs;

	SetBusy(true);
	UpdateStatus(ResStr(IDS_SUBSEARCH_SEARCHING));
	UpdateWindow();

	m_pTask = task;

	const uintptr_t hThread = _beginthreadex(nullptr, 0, SearchThreadProc, task, 0, nullptr);
	if (!hThread) {
		m_pTask = nullptr;
		task->refs = 1; // the thread never took its reference
		CSubSearchTask::Release(task);

		SetBusy(false);
		CStringW message;
		message.Format(ResStr(IDS_SUBSEARCH_FAILED), L"cannot start the search thread");
		UpdateStatus(message);
		return;
	}
	CloseHandle(reinterpret_cast<HANDLE>(hThread));

	SetTimer(SUBSEARCH_TIMER_ID, 100, nullptr);
}

void CSubtitleSearchDlg::PollSearch()
{
	CSubSearchTask* task = m_pTask;
	if (!task) {
		KillTimer(SUBSEARCH_TIMER_ID);
		return;
	}

	std::vector<SubSearch::CSubResult> results;
	CStringW errorMessage;
	{
		CAutoLock lock(&task->cs);
		if (!task->finished) {
			return;
		}
		results = std::move(task->results);
		errorMessage = task->errorMessage;
	}

	KillTimer(SUBSEARCH_TIMER_ID);
	StopSearch();

	m_results = std::move(results);
	FillResultsList();
	SetBusy(false);

	if (!errorMessage.IsEmpty() && m_results.empty()) {
		CStringW message;
		message.Format(ResStr(IDS_SUBSEARCH_FAILED), errorMessage.GetString());
		UpdateStatus(message);
	} else if (m_results.empty()) {
		UpdateStatus(ResStr(IDS_SUBSEARCH_NOTFOUND));
	} else {
		CStringW message;
		message.Format(ResStr(IDS_SUBSEARCH_FOUND), (int)m_results.size());
		if (!errorMessage.IsEmpty()) {
			message += L" ";
			message += ResStr(IDS_SUBSEARCH_PARTIAL);
		}
		UpdateStatus(message);
	}
}

void CSubtitleSearchDlg::StopSearch()
{
	if (::IsWindow(GetSafeHwnd())) {
		KillTimer(SUBSEARCH_TIMER_ID);
	}

	if (m_pTask) {
		CSubSearchTask* task = m_pTask;
		m_pTask = nullptr;
		CSubSearchTask::Release(task); // the thread may still run and will release its own reference
	}
}

void CSubtitleSearchDlg::DownloadSelected()
{
	if (m_bBusy) {
		return;
	}

	const int index = GetSelectedIndex();
	if (index < 0 || (size_t)index >= m_results.size()) {
		UpdateStatus(ResStr(IDS_SUBSEARCH_SELECT));
		return;
	}

	const SubSearch::CSubResult item = m_results[index];

	SetBusy(true);
	UpdateStatus(ResStr(IDS_SUBSEARCH_DOWNLOADING));
	UpdateWindow();

	std::vector<BYTE> data;
	CStringW errorMessage;
	bool bDownloaded = false;

	{
		CWaitCursor wait;
		bDownloaded = SubSearch::Download(item.downloadUrl, data, errorMessage);
	}

	if (!bDownloaded) {
		SetBusy(false);
		CStringW message;
		message.Format(ResStr(IDS_SUBSEARCH_DLFAILED), errorMessage.GetString());
		UpdateStatus(message);
		AfxMessageBox(message, MB_OK | MB_ICONERROR);
		return;
	}

	CStringW path = GetTargetPath(item);

	if (::PathFileExistsW(path)) {
		CStringW message;
		message.Format(ResStr(IDS_SUBSEARCH_OVERWRITE), path.GetString());
		if (IDYES != AfxMessageBox(message, MB_YESNO | MB_ICONQUESTION)) {
			SetBusy(false);
			return;
		}
	}

	if (!WriteFileData(path, data)) {
		// the movie folder may be read only (or on a network share), retry in the temp folder
		CStringW tempPath;
		const CStringW ext = GetFileExt(path);
		if (!m_bLocalFile || ext.IsEmpty()
				|| !GetTemporaryFilePath(ext, tempPath) || !WriteFileData(tempPath, data)) {
			SetBusy(false);
			CStringW message;
			message.Format(ResStr(IDS_SUBSEARCH_SAVEFAILED), path.GetString());
			UpdateStatus(message);
			AfxMessageBox(message, MB_OK | MB_ICONERROR);
			return;
		}
		path = tempPath;
	}

	m_savedPath = path;
	SetBusy(false);

	EndDialog(IDOK);
}

int CSubtitleSearchDlg::GetSelectedIndex()
{
	const int row = m_listResults.GetNextItem(-1, LVNI_SELECTED);
	if (row < 0) {
		return -1;
	}

	return (int)m_listResults.GetItemData(row);
}

SubSearch::CProvider CSubtitleSearchDlg::GetSelectedProvider() const
{
	const int sel = m_comboSource.GetCurSel();
	if (sel < 0) {
		return m_provider;
	}

	int i = 0;
	for (const SubSearch::CProviderInfo* info = SubSearch::GetProviders(); info->name; info++, i++) {
		if (i == sel) {
			return info->id;
		}
	}

	return m_provider;
}

void CSubtitleSearchDlg::OnCbnSelchangeSource()
{
	const SubSearch::CProvider provider = GetSelectedProvider();
	if (provider == m_provider) {
		return;
	}

	m_provider = provider;
	AfxGetAppSettings().strSubSearchProvider = SubSearch::GetProviderInfo(provider).key;

	// the listed results belong to the previous source, drop them
	if (!m_bBusy) {
		m_results.clear();
		m_listResults.DeleteAllItems();
	}

	UpdateResultColumns();
	UpdateStatus(ResStr(IDS_SUBSEARCH_HINT));

	// a different source means different results, search again right away
	if (m_bBusy) {
		return;
	}

	UpdateData(TRUE); // reads the movie name from the edit box
	CStringW query = m_query;
	query.Trim();
	if (!query.IsEmpty() || m_bLocalFile) {
		StartSearch();
	}
}

void CSubtitleSearchDlg::UpdateResultColumns()
{
	// the last three columns depend on the selected subtitle source
	while (m_listResults.DeleteColumn(0)) {
	}

	CRect rcList;
	m_listResults.GetClientRect(&rcList);

	int total = rcList.Width() - ::GetSystemMetrics(SM_CXVSCROLL);
	if (total < 240) {
		total = 240;
	}

	const int widthLang = std::max(56, total * 13 / 100);
	const int widthCol2 = std::max(48, total * 10 / 100);
	const int widthCol3 = std::max(44, total * 9 / 100);
	const int widthCol4 = std::max(72, total * 22 / 100);
	int widthName = total - widthLang - widthCol2 - widthCol3 - widthCol4;
	if (widthName < 120) {
		widthName = 120;
	}

	int titles[5] = { IDS_SUBSEARCH_COL_LANG, IDS_SUBSEARCH_COL_NAME, 0, 0, 0 };
	int widths[5] = { widthLang, widthName, widthCol2, widthCol3, widthCol4 };

	if (m_provider == SubSearch::CProvider::Xunlei) {
		titles[2] = IDS_SUBSEARCH_COL_DURATION;
		titles[3] = IDS_SUBSEARCH_COL_FORMAT;
		titles[4] = IDS_SUBSEARCH_COL_NOTE;
	} else {
		titles[2] = IDS_SUBSEARCH_COL_DL;
		titles[3] = IDS_SUBSEARCH_COL_RATING;
		titles[4] = IDS_SUBSEARCH_COL_FORMAT;
	}

	for (int i = 0; i < 5; i++) {
		m_listResults.InsertColumn(i, ResStr(titles[i]), LVCFMT_LEFT, widths[i]);
	}
}

void CSubtitleSearchDlg::FillResultsList()
{
	m_listResults.SetRedraw(FALSE);
	m_listResults.DeleteAllItems();

	const bool bXunlei = (m_provider == SubSearch::CProvider::Xunlei);

	int index = 0;
	for (const auto& item : m_results) {
		const int row = m_listResults.InsertItem(index, item.langName.IsEmpty() ? item.langId : item.langName);
		if (row < 0) {
			break;
		}

		CStringW str;
		m_listResults.SetItemText(row, 1, item.fileName);

		if (bXunlei) {
			m_listResults.SetItemText(row, 2, FormatSubtitleDuration(item.durationMs));
			m_listResults.SetItemText(row, 3, item.format.IsEmpty() ? CStringW(L"-") : item.format);
			m_listResults.SetItemText(row, 4, item.note);
		} else {
			str.Format(L"%d", item.downloads);
			m_listResults.SetItemText(row, 2, str);

			str.Format(L"%.1f", item.rating);
			m_listResults.SetItemText(row, 3, str);

			m_listResults.SetItemText(row, 4, item.format.IsEmpty() ? CStringW(L"-") : item.format);
		}

		m_listResults.SetItemData(row, index++);
	}

	if (!m_results.empty()) {
		m_listResults.SetItemState(0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
	}

	m_listResults.SetRedraw(TRUE);
	m_listResults.Invalidate();
}

void CSubtitleSearchDlg::UpdateStatus(const CStringW& text)
{
	::SetDlgItemTextW(GetSafeHwnd(), IDC_STATIC_SUB_STATUS, text);
}

void CSubtitleSearchDlg::SetBusy(bool bBusy)
{
	m_bBusy = bBusy;

	m_btnSearch.EnableWindow(!bBusy);
	m_editQuery.EnableWindow(!bBusy);
	m_comboSource.EnableWindow(!bBusy);
	m_comboLang.EnableWindow(!bBusy);
	m_listResults.EnableWindow(!bBusy);
}

CStringW CSubtitleSearchDlg::GetTargetPath(const SubSearch::CSubResult& item) const
{
	// only letters and digits are allowed in the extension
	CStringW ext;
	for (int i = 0; i < item.format.GetLength(); i++) {
		const wchar_t c = item.format[i];
		if ((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z')) {
			ext += c;
		}
	}
	if (ext.IsEmpty()) {
		ext = L"srt";
	}

	if (m_bLocalFile && !m_videoPath.IsEmpty()) {
		const CStringW dir  = GetFolderPath(m_videoPath);
		const CStringW base = GetFileName(GetRemoveFileExt(m_videoPath));
		if (!dir.IsEmpty() && !base.IsEmpty()) {
			// same folder and same name as the video file
			CStringW name;
			name.Format(L"%s.%s", base.GetString(), ext.GetString());
			return GetCombineFilePath(dir, name);
		}
	}

	// no local file (network stream, disc) - use the temp folder
	CStringW path;
	GetTemporaryFilePath(L"." + ext, path);
	return path;
}
