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
#include "DSUtil/HTTPAsync.h"
#include "DSUtil/FileHandle.h"
#include "DSUtil/text.h"
#include "rapidjsonHelper.h"
#include <ExtLib/zlib/zlib.h>
#include "SubtitleSearch.h"

namespace SubSearch
{
	namespace
	{
		constexpr LPCWSTR API_SEARCH = L"https://rest.opensubtitles.org/search/";
		constexpr LPCWSTR XUNLEI_API_SEARCH = L"https://api-shoulei-ssl.xunlei.com/oracle/subtitle?name=";

		constexpr DWORD DOWNLOAD_CHUNK = 32 * KILOBYTE;
		constexpr size_t MAX_RESPONSE_SIZE = 32 * MEGABYTE;

		// 迅雷字幕库 markers of the languages used by the library.
		const struct {
			LPCWSTR langId;
			LPCWSTR token;
		} s_xunleiLangTokens[] = {
			{ L"chi", L"简" }, { L"chi", L"中" },
			{ L"zht", L"繁" },
			{ L"eng", L"英" },
			{ L"jpn", L"日" },
			{ L"kor", L"韩" },
			{ L"fre", L"法" },
			{ L"ger", L"德" },
			{ L"spa", L"西班牙" },
			{ L"ita", L"意大利" },
			{ L"por", L"葡萄牙" },
			{ L"rus", L"俄" },
		};

		const CLangEntry s_languages[] = {
			{ L"All languages",         L"all" },
			{ L"Chinese (simplified)",  L"chi" },
			{ L"Chinese (traditional)", L"zht" },
			{ L"English",               L"eng" },
			{ L"Japanese",              L"jpn" },
			{ L"Korean",                L"kor" },
			{ L"French",                L"fre" },
			{ L"German",                L"ger" },
			{ L"Spanish",               L"spa" },
			{ L"Italian",               L"ita" },
			{ L"Portuguese",            L"por" },
			{ L"Russian",               L"rus" },
			{ nullptr, nullptr }
		};

		// Percent-encodes a string (UTF-8 based). Everything that is not a plain
		// unreserved character gets escaped, so '/', '+', '&' ... cannot break the URL.
		CStringW UrlEncodeW(const CStringW& str)
		{
			const CStringA utf8 = WStrToUTF8(str);

			CStringW out;
			out.Preallocate(utf8.GetLength() * 3);

			for (int i = 0; i < utf8.GetLength(); i++) {
				const BYTE c = (BYTE)utf8[i];
				const bool unreserved = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
										|| (c >= '0' && c <= '9')
										|| c == '-' || c == '_' || c == '.' || c == '~';
				if (unreserved) {
					out += (wchar_t)c;
				} else {
					out.AppendFormat(L"%%%02X", c);
				}
			}

			return out;
		}

		CStringW JsonStr(const rapidjson::Value& value, const char* name)
		{
			CStringW str;
			getJsonValue(value, name, str);
			return str;
		}

		int JsonInt(const rapidjson::Value& value, const char* name, const int def = 0)
		{
			const auto it = value.FindMember(name);
			if (it == value.MemberEnd()) {
				return def;
			}
			if (it->value.IsInt()) {
				return it->value.GetInt();
			}
			if (it->value.IsNumber()) {
				return (int)it->value.GetDouble();
			}
			if (it->value.IsString()) {
				return (int)wcstol(UTF8ToWStr(it->value.GetString()), nullptr, 10);
			}

			return def;
		}

		double JsonDouble(const rapidjson::Value& value, const char* name, const double def = 0.0)
		{
			const auto it = value.FindMember(name);
			if (it == value.MemberEnd()) {
				return def;
			}
			if (it->value.IsNumber()) {
				return it->value.GetDouble();
			}
			if (it->value.IsString()) {
				return wcstod(UTF8ToWStr(it->value.GetString()), nullptr);
			}

			return def;
		}

		// Simple blocking GET with a bounded response size.
		bool HttpGet(const CStringW& url, std::vector<BYTE>& data, CStringW& errorMessage, LPCWSTR header = L"")
		{
			data.clear();

			CHTTPAsync http;
			if (FAILED(http.Connect(url, http::connectTimeout, header))) {
				errorMessage = L"cannot connect to the server";
				return false;
			}

			size_t size = 0;
			for (;;) {
				data.resize(size + DOWNLOAD_CHUNK);

				DWORD dwRead = 0;
				const HRESULT hr = http.Read(data.data() + size, DOWNLOAD_CHUNK, dwRead, http::readTimeout);
				size += dwRead;

				if (hr != S_OK || dwRead == 0) {
					break;
				}
				if (size > MAX_RESPONSE_SIZE) {
					errorMessage = L"server response is too large";
					return false;
				}
			}
			data.resize(size);

			if (data.empty()) {
				errorMessage = L"empty server response";
				return false;
			}

			return true;
		}

		bool ParseResults(const std::vector<BYTE>& data, std::vector<CSubResult>& results, CStringW& errorMessage, const bool exactMatch)
		{
			if (data.size() < 2) {
				return false;
			}

			rapidjson::Document json;
			json.Parse(reinterpret_cast<const char*>(data.data()), data.size());
			if (json.HasParseError() || !json.IsArray()) {
				errorMessage = L"invalid server response";
				return false;
			}

			for (const auto& value : json.GetArray()) {
				if (!value.IsObject()) {
					continue;
				}

				CSubResult item;
				item.provider    = CProvider::OpenSubtitles;
				item.langId      = JsonStr(value, "SubLanguageID");
				item.langName    = JsonStr(value, "LanguageName");
				item.fileName    = JsonStr(value, "SubFileName");
				item.format      = JsonStr(value, "SubFormat");
				item.format.MakeLower();
				item.downloadUrl = JsonStr(value, "SubDownloadLink");
				item.movieName   = JsonStr(value, "MovieName");
				item.downloads   = JsonInt(value, "SubDownloadsCnt");
				item.rating      = JsonDouble(value, "SubRating");
				item.exactMatch  = exactMatch;

				if (item.downloadUrl.IsEmpty() || item.format.IsEmpty()) {
					continue;
				}

				results.emplace_back(std::move(item));
			}

			return true;
		}

		// The subtitle files are served gzip packed.
		bool GUnzip(const std::vector<BYTE>& in, std::vector<BYTE>& out)
		{
			out.clear();

			z_stream zs = {};
			if (inflateInit2(&zs, 15 + 32) != Z_OK) { // 32 enables automatic gzip/zlib header detection
				return false;
			}

			zs.next_in = const_cast<Bytef*>(in.data());
			zs.avail_in = (uInt)in.size();

			BYTE buffer[64 * KILOBYTE];
			int ret = Z_OK;
			for (;;) {
				zs.next_out = buffer;
				zs.avail_out = (uInt)sizeof(buffer);

				ret = inflate(&zs, Z_NO_FLUSH);
				if (ret != Z_OK && ret != Z_STREAM_END && ret != Z_BUF_ERROR) {
					break;
				}

				const size_t have = sizeof(buffer) - zs.avail_out;
				if (have) {
					out.insert(out.end(), buffer, buffer + have);
				}

				if (ret == Z_STREAM_END) {
					break;
				}
				if (zs.avail_in == 0 && have == 0) {
					break; // truncated stream
				}
			}

			inflateEnd(&zs);

			return ret == Z_STREAM_END && !out.empty();
		}

		UINT64 Sum64(const BYTE* data, const size_t size)
		{
			UINT64 sum = 0;
			for (size_t i = 0; i + 8 <= size; i += 8) {
				UINT64 qword;
				memcpy(&qword, data + i, sizeof(qword));
				sum += qword;
			}

			return sum;
		}

		bool IsProbablyText(const std::vector<BYTE>& data)
		{
			const size_t size = std::min<size_t>(data.size(), 4096);
			for (size_t i = 0; i < size; i++) {
				if (data[i] == 0) {
					return false; // binary data (VobSub, SUP, UTF-16 ...)
				}
			}

			return true;
		}

		bool IsValidUTF8(const std::vector<BYTE>& data)
		{
			const BYTE* p = data.data();
			const BYTE* end = p + data.size();

			while (p < end) {
				const BYTE c = *p;
				if (c < 0x80) {
					p++;
					continue;
				}

				int extra = 0;
				UINT32 cp = 0;
				if ((c & 0xE0) == 0xC0)      { extra = 1; cp = c & 0x1F; }
				else if ((c & 0xF0) == 0xE0) { extra = 2; cp = c & 0x0F; }
				else if ((c & 0xF8) == 0xF0) { extra = 3; cp = c & 0x07; }
				else {
					return false;
				}

				if (p + extra >= end) {
					return false;
				}

				for (int i = 1; i <= extra; i++) {
					const BYTE cc = p[i];
					if ((cc & 0xC0) != 0x80) {
						return false;
					}
					cp = (cp << 6) | (cc & 0x3F);
				}

				// reject overlong forms and surrogates
				if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800)
						|| (extra == 3 && cp < 0x10000) || (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) {
					return false;
				}

				p += extra + 1;
			}

			return true;
		}

		// Checks whether a Xunlei language list ("简体&英语") fits the selected language id.
		// Entries with an unknown language are kept, they are often the only Chinese ones.
		bool LangMatches(const CStringW& languages, const CStringW& langId)
		{
			if (langId.IsEmpty() || langId == L"all") {
				return true;
			}
			if (languages.IsEmpty()) {
				return true;
			}

			for (const auto& token : s_xunleiLangTokens) {
				if (langId == token.langId && languages.Find(token.token) >= 0) {
					return true;
				}
			}

			return false;
		}

		int GetLangRank(const CStringW& languages)
		{
			if (languages.Find(L"简") >= 0 || languages.Find(L"中") >= 0) {
				return 0;
			}
			if (languages.Find(L"繁") >= 0) {
				return 1;
			}
			if (languages.Find(L"英") >= 0) {
				return 2;
			}

			return 3;
		}

		// Parses the JSON returned by the Xunlei subtitle library:
		// { "code":0, "data":[ { "name":"...", "url":"...", "ext":"srt",
		//   "duration":6920520, "languages":["简体"], "extra_name":"(网友上传)" } ] }
		// The array contains null entries, they are skipped.
		bool ParseXunleiResults(const std::vector<BYTE>& data, const CStringW& langId, std::vector<CSubResult>& results)
		{
			if (data.size() < 2) {
				return false;
			}

			rapidjson::Document json;
			json.Parse(reinterpret_cast<const char*>(data.data()), data.size());
			if (json.HasParseError() || !json.IsObject()) {
				return false;
			}

			int code = 0;
			getJsonValue(json, "code", code);
			if (code != 0) {
				return false;
			}

			const auto dataIt = json.FindMember("data");
			if (dataIt == json.MemberEnd() || !dataIt->value.IsArray()) {
				return true;
			}

			for (const auto& value : dataIt->value.GetArray()) {
				if (!value.IsObject()) {
					continue;
				}

				CSubResult item;
				item.provider    = CProvider::Xunlei;
				item.fileName    = JsonStr(value, "name");
				item.downloadUrl = JsonStr(value, "url");
				item.format      = JsonStr(value, "ext");
				item.format.MakeLower();
				item.note        = JsonStr(value, "extra_name");

				item.downloadUrl.Trim();
				if (item.downloadUrl.IsEmpty()
						|| (!StartsWith(item.downloadUrl, L"http://") && !StartsWith(item.downloadUrl, L"https://"))) {
					continue;
				}

				CStringW languages;
				const auto langIt = value.FindMember("languages");
				if (langIt != value.MemberEnd() && langIt->value.IsArray()) {
					for (const auto& lang : langIt->value.GetArray()) {
						if (!lang.IsString()) {
							continue;
						}

						CStringW str = UTF8ToWStr(lang.GetString());
						str.Trim();
						if (str.IsEmpty() || str == L"默认") {
							continue;
						}

						if (!languages.IsEmpty()) {
							languages += L"/";
						}
						languages += str;
					}
				}

				if (!LangMatches(languages, langId)) {
					continue;
				}

				item.langName   = languages;
				item.durationMs = (UINT64)std::max(0, JsonInt(value, "duration", 0));

				if (item.fileName.IsEmpty()) {
					item.fileName = GetFileName(item.downloadUrl);
				}
				if (item.fileName.IsEmpty()) {
					item.fileName = L"subtitle";
				}
				if (item.format.IsEmpty()) {
					item.format = GetFileExt(item.fileName);
					item.format.TrimLeft('.');
					item.format.MakeLower();
				}
				if (item.format.IsEmpty()) {
					item.format = L"srt";
				}
				if (item.langName.IsEmpty()) {
					item.langName = L"-";
				}

				const bool duplicate = std::any_of(results.cbegin(), results.cend(),
					[&item](const CSubResult& r) { return r.downloadUrl.CompareNoCase(item.downloadUrl) == 0; });
				if (!duplicate) {
					results.emplace_back(std::move(item));
				}
			}

			return true;
		}

		void SortXunleiResults(std::vector<CSubResult>& results, const UINT64 durationMs)
		{
			std::stable_sort(results.begin(), results.end(), [durationMs](const CSubResult& a, const CSubResult& b) {
				const int rankA = GetLangRank(a.langName);
				const int rankB = GetLangRank(b.langName);
				if (rankA != rankB) {
					return rankA < rankB;
				}

				if (durationMs && a.durationMs && b.durationMs) {
					const UINT64 diffA = a.durationMs > durationMs ? a.durationMs - durationMs : durationMs - a.durationMs;
					const UINT64 diffB = b.durationMs > durationMs ? b.durationMs - durationMs : durationMs - b.durationMs;
					if (diffA != diffB) {
						return diffA < diffB;
					}
				}

				return a.fileName.CompareNoCase(b.fileName) < 0;
			});
		}

		bool SearchXunlei(const CStringW& query, const CStringW& langId, const UINT64 durationMs,
						  std::vector<CSubResult>& results, CStringW& errorMessage)
		{
			results.clear();

			if (query.IsEmpty()) {
				return true;
			}

			CStringW url(XUNLEI_API_SEARCH);
			url += UrlEncodeW(query);
			if (durationMs) {
				url.AppendFormat(L"&duration=%I64u", durationMs);
			}

			std::vector<BYTE> data;
			if (!HttpGet(url, data, errorMessage, L"Accept-Encoding: identity\r\n")) {
				return false;
			}

			if (!ParseXunleiResults(data, langId, results)) {
				errorMessage = L"invalid server response";
				return false;
			}

			// the duration filter of the library can be too strict, search again without it
			if (results.empty() && durationMs) {
				CStringW url2(XUNLEI_API_SEARCH);
				url2 += UrlEncodeW(query);

				std::vector<BYTE> data2;
				if (HttpGet(url2, data2, errorMessage, L"Accept-Encoding: identity\r\n")) {
					ParseXunleiResults(data2, langId, results);
				}
			}

			SortXunleiResults(results, durationMs);

			return true;
		}
	}

	const CLangEntry* GetLanguages()
	{
		return s_languages;
	}

	// 迅雷字幕库 must stay the first provider, it is also the default one.
	const CProviderInfo s_providers[] = {
		{ CProvider::Xunlei,        L"迅雷字幕库 (Xunlei)", L"xunlei" },
		{ CProvider::OpenSubtitles, L"OpenSubtitles",       L"opensubtitles" },
		{ CProvider::Xunlei,        nullptr,               nullptr }
	};

	const CProviderInfo* GetProviders()
	{
		return s_providers;
	}

	const CProviderInfo& GetProviderInfo(CProvider provider)
	{
		for (const CProviderInfo* info = s_providers; info->name; info++) {
			if (info->id == provider) {
				return *info;
			}
		}

		return s_providers[0];
	}

	CProvider GetProviderFromKey(const CStringW& key)
	{
		for (const CProviderInfo* info = s_providers; info->name; info++) {
			if (key.CompareNoCase(info->key) == 0) {
				return info->id;
			}
		}

		return s_providers[0].id;
	}

	static bool SearchOpenSubtitles(const CStringW& query, const CStringW& hash, const UINT64 fileSize, const CStringW& langId,
				std::vector<CSubResult>& results, CStringW& errorMessage);

	bool Search(CProvider provider, const CStringW& query, const CStringW& hash, const UINT64 fileSize,
				const CStringW& langId, const UINT64 durationMs,
				std::vector<CSubResult>& results, CStringW& errorMessage)
	{
		if (provider == CProvider::Xunlei) {
			return SearchXunlei(query, langId, durationMs, results, errorMessage);
		}

		return SearchOpenSubtitles(query, hash, fileSize, langId, results, errorMessage);
	}

	static bool SearchOpenSubtitles(const CStringW& query, const CStringW& hash, const UINT64 fileSize, const CStringW& langId,
				std::vector<CSubResult>& results, CStringW& errorMessage)
	{
		results.clear();
		errorMessage.Empty();

		const CStringW lang = langId.IsEmpty() ? CStringW(L"all") : langId;
		bool searched = false;
		bool failed = false;

		// 1) exact match by movie hash (available for local files only)
		if (!hash.IsEmpty() && fileSize > 0) {
			CStringW url(API_SEARCH);
			url += L"moviehash-" + hash + L"/moviebytesize-";
			url.AppendFormat(L"%I64u", fileSize);
			url += L"/sublanguageid-" + lang;

			std::vector<BYTE> data;
			CStringW error;
			if (HttpGet(url, data, error)) {
				std::vector<CSubResult> found;
				ParseResults(data, found, error, true);
				results = std::move(found);
				searched = true;
			} else {
				failed = true;
				errorMessage = error;
			}
		}

		// 2) full text search by movie/release name
		if (!query.IsEmpty()) {
			CStringW url(API_SEARCH);
			url += L"query-" + UrlEncodeW(query) + L"/sublanguageid-" + lang;

			std::vector<BYTE> data;
			CStringW error;
			if (HttpGet(url, data, error)) {
				std::vector<CSubResult> found;
				ParseResults(data, found, error, false);

				for (auto& item : found) {
					const bool duplicate = std::any_of(results.cbegin(), results.cend(),
						[&item](const CSubResult& r) { return r.downloadUrl == item.downloadUrl; });
					if (!duplicate) {
						results.emplace_back(std::move(item));
					}
				}

				searched = true;
				errorMessage.Empty();
			} else if (!searched) {
				failed = true;
				errorMessage = error;
			}
		}

		if (!searched && failed && errorMessage.IsEmpty()) {
			errorMessage = L"search failed";
		}

		return searched;
	}

	bool Download(const CStringW& url, std::vector<BYTE>& data, CStringW& errorMessage)
	{
		data.clear();
		errorMessage.Empty();

		if (url.IsEmpty()) {
			errorMessage = L"empty download link";
			return false;
		}

		std::vector<BYTE> packed;
		if (!HttpGet(url, packed, errorMessage)) {
			return false;
		}

		// gzip magic
		if (packed.size() > 2 && packed[0] == 0x1F && packed[1] == 0x8B) {
			std::vector<BYTE> unpacked;
			if (!GUnzip(packed, unpacked)) {
				errorMessage = L"cannot unpack the subtitle file";
				return false;
			}
			data.swap(unpacked);
		} else {
			data.swap(packed);
		}

		if (data.empty()) {
			errorMessage = L"the downloaded subtitle is empty";
			return false;
		}

		// A text subtitle without a BOM is decoded with the code page selected in the
		// options, which mangles most UTF-8 subtitles. Adding a BOM makes the subtitle
		// loader pick UTF-8 regardless of that setting.
		if (IsProbablyText(data)
				&& !(data.size() >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF)
				&& IsValidUTF8(data)) {
			const BYTE bom[3] = { 0xEF, 0xBB, 0xBF };
			data.insert(data.begin(), bom, bom + 3);
		}

		return true;
	}

	CStringW ComputeFileHash(const CStringW& filePath, UINT64& fileSize)
	{
		fileSize = 0;

		const HANDLE hFile = CreateFileW(filePath,
										 GENERIC_READ,
										 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
										 nullptr,
										 OPEN_EXISTING,
										 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
										 nullptr);
		if (hFile == INVALID_HANDLE_VALUE) {
			return L"";
		}

		LARGE_INTEGER liSize = {};
		if (!GetFileSizeEx(hFile, &liSize) || liSize.QuadPart < 2 * 65536) {
			CloseHandle(hFile);
			return L"";
		}

		fileSize = (UINT64)liSize.QuadPart;

		constexpr DWORD hashChunk = 65536;
		std::vector<BYTE> buffer(hashChunk);
		DWORD dwRead = 0;

		UINT64 hash = fileSize;
		bool ok = ReadFile(hFile, buffer.data(), hashChunk, &dwRead, nullptr) && dwRead == hashChunk;
		if (ok) {
			hash += Sum64(buffer.data(), dwRead);

			LARGE_INTEGER liPos = {};
			liPos.QuadPart = liSize.QuadPart - hashChunk;
			ok = SetFilePointerEx(hFile, liPos, nullptr, FILE_BEGIN)
				 && ReadFile(hFile, buffer.data(), hashChunk, &dwRead, nullptr) && dwRead == hashChunk;
			if (ok) {
				hash += Sum64(buffer.data(), dwRead);
			}
		}

		CloseHandle(hFile);

		if (!ok) {
			fileSize = 0;
			return L"";
		}

		CStringW str;
		str.Format(L"%016I64x", hash);

		return str;
	}

	CStringW MakeQueryFromFileName(const CStringW& filePath)
	{
		CStringW name = GetFileName(GetRemoveFileExt(filePath));

		CStringW query;
		query.Preallocate(name.GetLength());

		for (int i = 0; i < name.GetLength(); i++) {
			const wchar_t c = name[i];
			if (c == L'.' || c == L'_') {
				query += L' ';
			} else if (c != L'[' && c != L']' && c != L'{' && c != L'}') {
				query += c;
			}
		}

		query.Replace(L"  ", L" ");
		query.Trim();

		return query;
	}
}
