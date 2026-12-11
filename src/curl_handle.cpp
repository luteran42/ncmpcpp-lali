/***************************************************************************
 *   Copyright (C) 2008-2021 by Andrzej Rybczak                            *
 *   andrzej@rybczak.net                                                   *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA.              *
 ***************************************************************************/

#include "curl_handle.h"

#include <cstdlib>

namespace
{
	// Avoid downloading absurdly large responses by accident. Lyrics pages are
	// tiny, so 8 MiB is far more than enough.
	const size_t max_response_size = 8 * 1024 * 1024;

	struct WriteContext
	{
		std::string *data;
		bool exceeded;
	};

	size_t write_data(char *buffer, size_t size, size_t nmemb, void *data)
	{
		WriteContext *ctx = static_cast<WriteContext *>(data);
		size_t result = size*nmemb;
		if (ctx->data->size() + result > max_response_size)
		{
			ctx->exceeded = true;
			return 0;
		}
		ctx->data->append(buffer, result);
		return result;
	}
}

CURLcode Curl::perform(std::string &data, const std::string &URL, const std::string &referer, bool follow_redirect, unsigned timeout, long *http_code)
{
	CURLcode result;
	CURL *c = curl_easy_init();
	if (c == nullptr)
		return CURLE_FAILED_INIT;

	WriteContext ctx = { &data, false };

	curl_easy_setopt(c, CURLOPT_URL, URL.c_str());
	curl_easy_setopt(c, CURLOPT_USERAGENT, "Mozilla/5.0 (compatible; ncmpcpp/" VERSION ")");
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_data);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, &ctx);
	curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, static_cast<long>(timeout));
	// A connection that succeeds but then stalls would otherwise hang the
	// background thread forever, so bound the whole transfer as well.
	curl_easy_setopt(c, CURLOPT_TIMEOUT, static_cast<long>(timeout) * 3);
	curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1);
	curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(c, CURLOPT_MAXREDIRS, 10L);
#if LIBCURL_VERSION_NUM >= 0x075500
	curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "http,https");
#endif
	if (follow_redirect)
		curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
	if (!referer.empty())
		curl_easy_setopt(c, CURLOPT_REFERER, referer.c_str());
	result = curl_easy_perform(c);
	if (ctx.exceeded && result == CURLE_WRITE_ERROR)
		result = CURLE_FILESIZE_EXCEEDED;
	if (http_code != nullptr)
	{
		long code = 0;
		curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
		*http_code = code;
	}
	curl_easy_cleanup(c);
	return result;
}

std::string Curl::escape(const std::string &s)
{
	char *cs = curl_easy_escape(0, s.c_str(), s.length());
	std::string result(cs);
	curl_free(cs);
	return result;
}
