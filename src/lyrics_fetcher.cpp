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

#include "config.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/replace.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/regex.hpp>

#ifdef HAVE_TAGLIB_H
#include <fileref.h>
#include <tpropertymap.h>
#endif // HAVE_TAGLIB_H

#include "charset.h"
#include "curl_handle.h"
#include "lyrics_fetcher.h"
#include "settings.h"
#include "utility/html.h"
#include "utility/string.h"

namespace {

// Maps common Latin-1 and Latin Extended-A letters to lowercase ASCII so that
// names can be matched regardless of accents. Other characters are ignored.
const char *latinToAscii(unsigned int cp)
{
	if ((cp >= 0xC0 && cp <= 0xC5) || (cp >= 0xE0 && cp <= 0xE5)
	    || (cp >= 0x100 && cp <= 0x105))
		return "a";
	if (cp == 0xC6 || cp == 0xE6)
		return "ae";
	if (cp == 0xC7 || cp == 0xE7 || (cp >= 0x106 && cp <= 0x10D))
		return "c";
	if (cp == 0xD0 || cp == 0xF0 || (cp >= 0x10E && cp <= 0x111))
		return "d";
	if ((cp >= 0xC8 && cp <= 0xCB) || (cp >= 0xE8 && cp <= 0xEB)
	    || (cp >= 0x112 && cp <= 0x11B))
		return "e";
	if (cp >= 0x11C && cp <= 0x123)
		return "g";
	if (cp >= 0x124 && cp <= 0x127)
		return "h";
	if ((cp >= 0xCC && cp <= 0xCF) || (cp >= 0xEC && cp <= 0xEF)
	    || (cp >= 0x128 && cp <= 0x131))
		return "i";
	if (cp == 0x132 || cp == 0x133)
		return "ij";
	if (cp == 0x134 || cp == 0x135)
		return "j";
	if (cp >= 0x136 && cp <= 0x138)
		return "k";
	if (cp >= 0x139 && cp <= 0x142)
		return "l";
	if (cp == 0xD1 || cp == 0xF1 || (cp >= 0x143 && cp <= 0x14B))
		return "n";
	if ((cp >= 0xD2 && cp <= 0xD6) || cp == 0xD8
	    || (cp >= 0xF2 && cp <= 0xF6) || cp == 0xF8
	    || (cp >= 0x14C && cp <= 0x151))
		return "o";
	if (cp == 0x152 || cp == 0x153)
		return "oe";
	if (cp >= 0x154 && cp <= 0x159)
		return "r";
	if ((cp >= 0x15A && cp <= 0x161) || cp == 0x17F)
		return "s";
	if (cp == 0xDF)
		return "ss";
	if (cp >= 0x162 && cp <= 0x167)
		return "t";
	if (cp == 0xDE || cp == 0xFE)
		return "th";
	if ((cp >= 0xD9 && cp <= 0xDC) || (cp >= 0xF9 && cp <= 0xFC)
	    || (cp >= 0x168 && cp <= 0x173))
		return "u";
	if (cp >= 0x174 && cp <= 0x175)
		return "w";
	if (cp == 0xDD || cp == 0xFD || cp == 0xFF
	    || (cp >= 0x176 && cp <= 0x178))
		return "y";
	if (cp >= 0x179 && cp <= 0x17E)
		return "z";
	return nullptr;
}

std::string normalizeForComparison(const std::string &s)
{
	std::string result;
	for (size_t i = 0; i < s.size();)
	{
		unsigned char c = s[i++];
		unsigned int cp = c;
		if (c >= 0x80)
		{
			int extra;
			if ((c & 0xE0) == 0xC0)
			{
				cp = c & 0x1F;
				extra = 1;
			}
			else if ((c & 0xF0) == 0xE0)
			{
				cp = c & 0x0F;
				extra = 2;
			}
			else if ((c & 0xF8) == 0xF0)
			{
				cp = c & 0x07;
				extra = 3;
			}
			else
				continue;
			while (extra-- > 0 && i < s.size())
				cp = (cp << 6) | (s[i++] & 0x3F);
		}
		if (cp < 0x80)
		{
			if (std::isalnum(cp))
				result += static_cast<char>(std::tolower(cp));
		}
		else if (const char *ascii = latinToAscii(cp))
			result += ascii;
	}
	return result;
}

std::string unescapedText(const std::string &s)
{
	std::string result = unescapeHtmlUtf8(s);
	unescapeHtmlEntities(result);
	return result;
}

std::string normalizedBasename(const std::string &href)
{
	std::string base = getBasename(href);
	if (base.size() >= 5 && base.compare(base.size() - 5, 5, ".html") == 0)
		base.erase(base.size() - 5);
	return normalizeForComparison(base);
}

std::string findAzLyricsArtistPage(const std::string &artist, const std::string &index)
{
	const std::string target = normalizeForComparison(artist);
	if (target.empty())
		return "";

	std::vector<std::string> words;
	boost::split(words, artist, boost::is_any_of(" \t"), boost::token_compress_on);
	std::string reversed;
	if (words.size() > 1)
	{
		reversed = words.back();
		for (size_t i = 0; i + 1 < words.size(); ++i)
			reversed += words[i];
		reversed = normalizeForComparison(reversed);
	}

	boost::regex rx("<a\\s+href=\"([a-z0-9]+/[^\"]+\\.html)\"[^>]*>([^<]*)</a>");
	auto first = boost::sregex_iterator(index.begin(), index.end(), rx);
	auto last = boost::sregex_iterator();
	for (; first != last; ++first)
	{
		std::string href = (*first)[1].str();
		std::string text = normalizeForComparison(unescapedText((*first)[2].str()));
		std::string base = normalizedBasename(href);
		if (text == target || base == target
		    || (!reversed.empty() && (text == reversed || base == reversed)))
			return href;
	}
	return "";
}

std::string findAzLyricsSongPage(const std::string &title, const std::string &artist_page)
{
	const std::string target = normalizeForComparison(title);
	if (target.empty())
		return "";

	std::string prefix;
	boost::regex rx("<a\\s+href=\"(/lyrics/[^\"]+\\.html)\"[^>]*>([^<]*)</a>");
	auto first = boost::sregex_iterator(artist_page.begin(), artist_page.end(), rx);
	auto last = boost::sregex_iterator();
	for (; first != last; ++first)
	{
		std::string href = (*first)[1].str();
		std::string text = normalizeForComparison(unescapedText((*first)[2].str()));
		std::string base = normalizedBasename(href);
		if (text == target || base == target)
			return href;
		if (prefix.empty()
		    && (text.compare(0, target.size(), target) == 0
		        || base.compare(0, target.size(), target) == 0))
			prefix = href;
	}
	return prefix;
}

}

std::istream &operator>>(std::istream &is, LyricsFetcher_ &fetcher)
{
	std::string s;
	is >> s;
	if (s == "genius")
		fetcher = std::make_unique<GeniusFetcher>();
	else if (s == "justsomelyrics")
		fetcher = std::make_unique<JustSomeLyricsFetcher>();
	else if (s == "jahlyrics")
		fetcher = std::make_unique<JahLyricsFetcher>();
	else if (s == "plyrics")
		fetcher = std::make_unique<PLyricsFetcher>();
	else if (s == "tekstowo")
		fetcher = std::make_unique<TekstowoFetcher>();
	else if (s == "zeneszoveg")
		fetcher = std::make_unique<ZeneszovegFetcher>();
	else if (s == "azlyrics")
		fetcher = std::make_unique<AzLyricsFetcher>();
	else if (s == "darklyrics")
		fetcher = std::make_unique<DarkLyricsFetcher>();
	else if (s == "internet")
		fetcher = std::make_unique<InternetLyricsFetcher>();
#ifdef HAVE_TAGLIB_H
	else if (s == "tags")
		fetcher = std::make_unique<TagsLyricsFetcher>();
#endif // HAVE_TAGLIB_H
	else
		is.setstate(std::ios::failbit);
	return is;
}

const char LyricsFetcher::msgNotFound[] = "Not found";

LyricsFetcher::Result LyricsFetcher::fetch(const std::string &artist,
                                           const std::string &title,
                                           [[maybe_unused]] const MPD::Song &song)
{
	Result result;
	result.first = false;
	
	std::string url = urlTemplate();
	boost::replace_all(url, "%artist%", Curl::escape(artist));
	boost::replace_all(url, "%title%", Curl::escape(title));

	std::string data;
	CURLcode code = Curl::perform(data, url, "", true);
	
	if (code != CURLE_OK)
	{
		result.second = curl_easy_strerror(code);
		return result;
	}

	//std::cerr << "URL: " << url << "\n";
	//std::cerr << "Data: " << data << "\n";

	return process(std::move(data));
}

LyricsFetcher::Result LyricsFetcher::process(std::string data)
{
	Result result;
	result.first = false;

	auto lyrics = getContent(regex(), data);

	if (lyrics.empty() || notLyrics(data))
	{
		//std::cerr << "Empty: " << lyrics.empty() << "\n";
		//std::cerr << "Not Lyrics: " << notLyrics(data) << "\n";
		result.second = msgNotFound;
		return result;
	}

	data.clear();
	for (auto it = lyrics.begin(); it != lyrics.end(); ++it)
	{
		postProcess(*it);
		if (!it->empty())
		{
			data += *it;
			if (it != lyrics.end() - 1)
				data += "\n\n";
		}
	}

	result.second = data;
	result.first = true;
	return result;
}

std::vector<std::string> LyricsFetcher::getContent(const char *regex_,
                                                   const std::string &data)
{
	std::vector<std::string> result;
	boost::regex rx(regex_);
	auto first = boost::sregex_iterator(data.begin(), data.end(), rx);
	auto last = boost::sregex_iterator();
	for (; first != last; ++first)
	{
		std::string content;
		for (size_t i = 1; i < first->size(); ++i)
			content += first->str(i);
		result.push_back(std::move(content));
	}
	return result;
}

void LyricsFetcher::postProcess(std::string &data) const
{
	data = unescapeHtmlUtf8(data);
	stripHtmlTags(data);
	// Remove indentation from each line and collapse multiple newlines into one.
	std::vector<std::string> lines;
	boost::split(lines, data, boost::is_any_of("\r\n"));
	for (auto &line : lines)
		boost::trim(line);
	auto last = std::unique(
		lines.begin(),
		lines.end(),
		[](std::string &a, std::string &b) { return a.empty() && b.empty(); });
	lines.erase(last, lines.end());
	data = boost::algorithm::join(lines, "\n");
	boost::trim(data);
}

/**********************************************************************/

LyricsFetcher::Result GoogleLyricsFetcher::fetch(const std::string &artist,
                                                 const std::string &title,
                                                 const MPD::Song &song)
{
	Result result;
	result.first = false;
	
	std::string search_str;
	if (siteKeyword() != nullptr)
	{
		search_str += "site:";
		search_str += Curl::escape(siteKeyword());
	}
	else
		search_str = "lyrics";
	search_str += "+";
	search_str += Curl::escape(artist);
	search_str += "+";
	search_str += Curl::escape(title);
	
	std::string google_url = "https://www.google.com/search?hl=en&ie=UTF-8&oe=UTF-8&q=";
	google_url += search_str;
	google_url += "&btnI=I%27m+Feeling+Lucky";
	
	std::string data;
	CURLcode code = Curl::perform(data, google_url, google_url);
	
	if (code != CURLE_OK)
	{
		result.second = curl_easy_strerror(code);
		return result;
	}

	auto urls = getContent("(?i)<a\\s+href=\"(?:https?://(?:www\\.)?google\\.[a-z.]+/url\\?q=)?([^\"&>]+).*?\">here</a>", data);

	if (urls.empty() || !isURLOk(urls[0]))
	{
		result.second = msgNotFound;
		return result;
	}

	data = unescapeHtmlUtf8(urls[0]);

	URL = data;
	return LyricsFetcher::fetch("", "", song);
}

bool GoogleLyricsFetcher::isURLOk(const std::string &url)
{
	return url.find(siteKeyword()) != std::string::npos;
}

LyricsFetcher::Result GeniusFetcher::fetch(const std::string &artist,
                                           const std::string &title,
                                           const MPD::Song &song)
{
	// Google's "I'm Feeling Lucky" search no longer returns the target URL in
	// the response body, so use Genius' own search API to find the song page.
	std::string search_url = "https://genius.com/api/search/song?q=";
	search_url += Curl::escape(artist + " " + title);

	std::string data;
	CURLcode code = Curl::perform(data, search_url);
	if (code == CURLE_OK)
	{
		auto urls = getContent("\"url\":\"(https://genius\\.com/[^\"]+-lyrics)\"", data);
		if (!urls.empty())
		{
			URL = urls[0];
			return LyricsFetcher::fetch("", "", song);
		}
	}

	// Fall back to the old Google based lookup.
	return GoogleLyricsFetcher::fetch(artist, title, song);
}

LyricsFetcher::Result AzLyricsFetcher::fetch(const std::string &artist,
                                             const std::string &title,
                                             const MPD::Song &song)
{
	const std::string normalized_artist = normalizeForComparison(artist);
	const std::string normalized_title = normalizeForComparison(title);

	// Most AZLyrics URLs follow the same simple pattern, so try that first to
	// avoid fetching the artist index and artist page.
	if (!normalized_artist.empty() && !normalized_title.empty())
	{
		std::string url = "https://www.azlyrics.com/lyrics/"
		                  + normalized_artist + "/" + normalized_title + ".html";
		std::string data;
		if (Curl::perform(data, url, "", true) == CURLE_OK)
		{
			auto result = process(std::move(data));
			if (result.first)
				return result;
		}
	}

	if (!normalized_artist.empty())
	{
		std::string index_url = "https://www.azlyrics.com/";
		if (normalized_artist[0] >= 'a' && normalized_artist[0] <= 'z')
			index_url += normalized_artist[0];
		else
			index_url += "19";
		index_url += ".html";

		std::string index_data;
		if (Curl::perform(index_data, index_url, "", true) == CURLE_OK)
		{
			std::string artist_page = findAzLyricsArtistPage(artist, index_data);
			if (!artist_page.empty())
			{
				std::string artist_data;
				std::string artist_url = "https://www.azlyrics.com/" + artist_page;
				if (Curl::perform(artist_data, artist_url, "", true) == CURLE_OK)
				{
					std::string song_page = findAzLyricsSongPage(title, artist_data);
					if (!song_page.empty())
					{
						std::string url = "https://www.azlyrics.com" + song_page;
						std::string data;
						if (Curl::perform(data, url, "", true) == CURLE_OK)
						{
							auto result = process(std::move(data));
							if (result.first)
								return result;
						}
					}
				}
			}
		}
	}

	// Fall back to the old Google based lookup.
	return GoogleLyricsFetcher::fetch(artist, title, song);
}

LyricsFetcher::Result TekstowoFetcher::fetch(const std::string &artist,
                                             const std::string &title,
                                             const MPD::Song &song)
{
	std::string search_url = "https://www.tekstowo.pl/szukaj/";
	search_url += Curl::escape(artist);
	search_url += ",";
	search_url += Curl::escape(title);

	std::string data;
	if (Curl::perform(data, search_url, "", true) == CURLE_OK)
	{
		const std::string target_artist = normalizeForComparison(artist);
		const std::string target_title = normalizeForComparison(title);
		if (!target_artist.empty() && !target_title.empty())
		{
			boost::regex rx("<a\\s+href=\"(/[^\"]+)\"\\s+class=\"title\"[^>]*>([^<]*)</a>");
			auto first = boost::sregex_iterator(data.begin(), data.end(), rx);
			auto last = boost::sregex_iterator();
			std::string result_url;
			for (; first != last; ++first)
			{
				std::string href = (*first)[1].str();
				std::string text = normalizeForComparison(unescapedText((*first)[2].str()));
				if (text.find(target_artist) != std::string::npos
				    && text.find(target_title) != std::string::npos)
				{
					if (result_url.empty())
						result_url = href;
					if (text == target_artist + target_title)
					{
						result_url = href;
						break;
					}
				}
			}
			if (!result_url.empty())
			{
				std::string song_data;
				std::string url = "https://www.tekstowo.pl" + result_url;
				if (Curl::perform(song_data, url, "", true) == CURLE_OK)
				{
					auto result = process(std::move(song_data));
					if (result.first)
						return result;
				}
			}
		}
	}

	// Fall back to the old Google based lookup.
	return GoogleLyricsFetcher::fetch(artist, title, song);
}

LyricsFetcher::Result DarkLyricsFetcher::fetch(const std::string &artist,
                                               const std::string &title,
                                               const MPD::Song &song)
{
	current_title = title;
	return GoogleLyricsFetcher::fetch(artist, title, song);
}
void DarkLyricsFetcher::postProcess(std::string &data) const
{
	try {
		// Escape any special regex characters in the song title
		std::string escaped_title = boost::regex_replace(current_title, boost::regex("[.^$|()\\[\\]{}*+?\\\\]"), "\\\\$&");
		
		// Match the <h3> tag with the title, and capture EVERYTHING after it
		std::string pattern = "(?is)<h3>(?:(?!</h3>).)*?" + escaped_title + ".*?</h3>(.*)";
		boost::regex rx(pattern);
		boost::smatch match;
		
		if (boost::regex_search(data, match, rx)) {
			std::string song_data = match[1].str(); 
			
			// Cut off the text as soon as the next song's <h3> tag starts
			size_t next_h3 = song_data.find("<h3>");
			if (next_h3 != std::string::npos) {
				song_data = song_data.substr(0, next_h3);
			}
			
			data = song_data;
		}
	} catch (...) {}
	
	// Pass it back to the default postProcess to strip the remaining HTML tags
	LyricsFetcher::postProcess(data);
}


/**********************************************************************/

LyricsFetcher::Result InternetLyricsFetcher::fetch(const std::string &artist,
                                                   const std::string &title,
                                                   const MPD::Song &song)
{
	GoogleLyricsFetcher::fetch(artist, title, song);
	LyricsFetcher::Result result;
	result.first = false;
	result.second = "The following site may contain lyrics for this song: ";
	result.second += URL;
	return result;
}

bool InternetLyricsFetcher::isURLOk(const std::string &url)
{
	URL = url;
	return false;
}

#ifdef HAVE_TAGLIB_H
LyricsFetcher::Result TagsLyricsFetcher::fetch([[maybe_unused]] const std::string &artist,
                                               [[maybe_unused]] const std::string &title,
                                               const MPD::Song &song)
{
	LyricsFetcher::Result result;
	result.first = false;

	std::string path;
	if (song.isFromDatabase())
		path += Config.mpd_music_dir;
	path += song.getURI();

	TagLib::FileRef f(path.c_str());
	if (f.isNull())
	{
		result.second = "Could not open file";
		return result;
	}

	TagLib::PropertyMap properties = f.file()->properties();

	if (properties.contains("LYRICS"))
	{
		result.first = true;
		result.second = properties["LYRICS"].toString("\n\n").to8Bit(true);
	}
	else if (properties.contains("UNSYNCEDLYRICS"))
	{
		result.first = true;
		result.second = properties["UNSYNCEDLYRICS"].toString("\n\n").to8Bit(true);
	}
	else
		result.second = "No lyrics in tags";

	return result;
}
#endif // HAVE_TAGLIB_H
