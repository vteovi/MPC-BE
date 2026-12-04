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

// Online subtitle search. More than one subtitle library ("provider") is
// supported - the Xunlei subtitle library (迅雷字幕库) is the first and default
// one, OpenSubtitles is kept as an alternative source.

namespace SubSearch
{
	enum class CProvider
	{
		Xunlei = 0,    // 迅雷字幕库 - public API, no account required
		OpenSubtitles  // rest.opensubtitles.org
	};

	struct CProviderInfo
	{
		CProvider id;
		LPCWSTR   name; // shown in the "Subtitle source" combobox
		LPCWSTR   key;  // stored in the settings (lower case, no spaces)
	};

	// Providers in display order (Xunlei first), terminated by an entry with name == nullptr.
	const CProviderInfo* GetProviders();

	// Returns the info of 'provider', never nullptr.
	const CProviderInfo& GetProviderInfo(CProvider provider);

	// Maps a provider key from the settings to a provider (falls back to the first one).
	CProvider GetProviderFromKey(const CStringW& key);

	struct CSubResult
	{
		CProvider provider = CProvider::Xunlei;
		CStringW langId;      // "chi"
		CStringW langName;    // "Chinese (simplified)" / "简体"
		CStringW fileName;    // sub file name as published
		CStringW format;      // "srt", "ass", ...
		CStringW downloadUrl; // direct link to the subtitle
		CStringW movieName;
		CStringW note;        // additional info (uploader, machine translation ...)
		UINT64   durationMs = 0;
		int      downloads = 0;
		double   rating    = 0.0;
		bool     exactMatch = false; // found by movie hash
	};

	struct CLangEntry
	{
		LPCWSTR name;
		LPCWSTR id;
	};

	// List of the most common languages, terminated by { nullptr, nullptr }.
	const CLangEntry* GetLanguages();

	// Searches the given provider.
	// 'query'      - movie name or release name (empty to skip)
	// 'hash'       - OpenSubtitles movie hash (empty to skip, OpenSubtitles only)
	// 'fileSize'   - size of the video file (0 to skip, OpenSubtitles only)
	// 'langId'     - "all" or a 3 letter language id
	// 'durationMs' - duration of the current video in milliseconds (0 if unknown)
	bool Search(CProvider provider, const CStringW& query, const CStringW& hash, const UINT64 fileSize,
				const CStringW& langId, const UINT64 durationMs,
				std::vector<CSubResult>& results, CStringW& errorMessage);

	// Downloads a subtitle, unpacks it if needed (gzip) and normalizes the text encoding.
	bool Download(const CStringW& url, std::vector<BYTE>& data, CStringW& errorMessage);

	// OpenSubtitles movie hash (first + last 64 KiB + file size), lowercase hex, empty on failure.
	CStringW ComputeFileHash(const CStringW& filePath, UINT64& fileSize);

	// Builds a search query out of a file name, e.g. "Inception.2010.1080p.BluRay-GRP" -> "Inception 2010 1080p BluRay-GRP".
	CStringW MakeQueryFromFileName(const CStringW& filePath);
}
