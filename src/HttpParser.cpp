#include "HttpParser.h"

#include <iterator>
#include <format>
#include <array>
#include <algorithm>
#include <unordered_set>
#include <functional>

#ifdef __WITH_ZLIB__
#include <zlib.h>
#endif

#include "HttpParserException.h"

#ifndef __LINUX__
#pragma warning(disable: 26800)
#endif

static const std::unordered_set<std::string> methods =
{
	"HEAD",
	"PUT",
	"POST",
	"PATCH",
	"OPTIONS",
	"DELETE",
	"CONNECT",
	"GET",
	"TRACE",
	"QUERY"
};

static constexpr std::string_view chunkEncoded = "chunked";

#ifdef __WITH_ZLIB__
static constexpr std::string_view deflateEncoded = "deflate";
static constexpr std::string_view gzipEncoded = "gzip";

static std::string decompress(std::string_view input, int mode);
#endif

namespace web
{
	const std::unordered_map<std::string_view, std::function<void(HttpParser&, std::string_view)>> HttpParser::contentTypeParsers =
	{
		{ HttpParser::urlEncoded, [](HttpParser& parser, std::string_view data) { parser.parseQueryParameter(data); } },
		{ HttpParser::jsonEncoded, [](HttpParser& parser, std::string_view data) { parser.jsonParser.setJSONData(data); } },
		{ HttpParser::multipartEncoded, [](HttpParser& parser, std::string_view data) { parser.parseMultipart(data); } },
	};

	HttpParser::ReadOnlyBuffer::ReadOnlyBuffer(std::string_view view)
	{
		char* data = const_cast<char*>(view.data());

		setg(data, data, data + view.size());
	}

	std::string HttpParser::mergeChunks() const
	{
		std::string result;

		result.reserve(chunksSize);

		std::ranges::for_each(chunks, [&result](const std::string& value) { result += value; });

		return result;
	}

	void HttpParser::parseQueryParameter(std::string_view rawParameters)
	{
		std::string key;
		std::string value;
		bool equal = false;

		if (rawParameters.find("HTTP") != std::string_view::npos)
		{
			rawParameters.remove_suffix(httpVersion.size());
		}

		std::string decodedParameters = web::decodeUrl(rawParameters);

		for (size_t nextKeyValuePair = 0; nextKeyValuePair < decodedParameters.size(); nextKeyValuePair++)
		{
			if (decodedParameters[nextKeyValuePair] == '&')
			{
				equal = false;

				queryParameters.try_emplace(move(key), move(value));

				continue;
			}

			if (!equal)
			{
				equal = decodedParameters[nextKeyValuePair] == '=';

				if (equal)
				{
					continue;
				}
			}

			equal ? value += decodedParameters[nextKeyValuePair] : key += decodedParameters[nextKeyValuePair];
		}

		queryParameters.try_emplace(move(key), move(value));
	}

	void HttpParser::parseMultipart(std::string_view data)
	{
		constexpr std::string_view boundaryText = "boundary=";

		const std::string& contentType = headers["Content-Type"];
		size_t index = contentType.find(boundaryText);

		if (index == std::string_view::npos)
		{
			throw std::runtime_error(std::format("Can't find {}", boundaryText));
		}

		std::string boundary = std::format("--{}", std::string_view(contentType.begin() + index + boundaryText.size(), contentType.end()));
		std::boyer_moore_horspool_searcher searcher(boundary.begin(), boundary.end());
		std::string_view::const_iterator current = std::search(data.begin(), data.end(), searcher);

		while (true)
		{
			std::string_view::const_iterator next = std::search(current + 1, data.end(), searcher);

			if (next == data.end())
			{
				break;
			}

			multiparts.emplace_back(std::string_view(current + boundary.size(), next));

			current = std::search(next, data.end(), searcher);
		}
	}

	void HttpParser::parseContentType()
	{
		if (auto it = headers.find(contentTypeHeader); it != headers.end())
		{
			for (const auto& [encodeType, parser] : contentTypeParsers)
			{
				if (it->second.find(encodeType) != std::string::npos)
				{
					parser(*this, chunksSize ? this->mergeChunks() : body);

					break;
				}
			}
		}
	}

	void HttpParser::parseCookies()
	{
		auto it = headers.find("Cookie");

		if (it == headers.end())
		{
			return;
		}

		std::string_view header = it->second;

		// TODO: Add HttpOnly and Secure support

		while (header.size())
		{
			size_t separator = header.find(';');
			std::string_view pair = header.substr(0, separator);

			while (pair.size() && std::isspace(static_cast<unsigned char>(pair.front())))
			{
				pair.remove_prefix(1);
			}

			while (pair.size() && std::isspace(static_cast<unsigned char>(pair.back())))
			{
				pair.remove_suffix(1);
			}

			size_t equals = pair.find('=');

			if (equals != std::string_view::npos && equals > 0)
			{
				cookies.emplace(pair.substr(0, equals), pair.substr(equals + 1));
			}

			if (separator == std::string_view::npos)
			{
				break;
			}

			header.remove_prefix(separator + 1);
		}
	}

	void HttpParser::parseChunkEncoded(std::string_view httpMessage, bool isUtf8)
	{
		size_t chunksStart = httpMessage.find(crlfcrlf);

		if (chunksStart == std::string_view::npos)
		{
			throw std::runtime_error(std::format("Can't find chunks start in {}", httpMessage));
		}

		chunksStart += crlfcrlf.size();

		if (chunksStart >= httpMessage.size())
		{
			throw std::runtime_error(std::format("Wrong stat chunks format in {}", httpMessage));
		}

		size_t chunksEnd = httpMessage.rfind(crlfcrlf);

		if (chunksEnd == std::string_view::npos)
		{
			throw std::runtime_error(std::format("Can't find chunks start in {}", httpMessage));
		}

		chunksEnd += crlfcrlf.size();

		if (chunksEnd > httpMessage.size())
		{
			throw std::runtime_error(std::format("Wrong end chunks format in {}", httpMessage));
		}

		ReadOnlyBuffer buffer(std::string_view(httpMessage.data() + chunksStart, chunksEnd - chunksStart));
		std::istringstream chunksData;

		static_cast<std::ios&>(chunksData).rdbuf(&buffer);

		chunksSize = 0;

		while (true)
		{
			std::string size;
			std::string value;

			std::getline(chunksData, size);

			size.pop_back(); // \r symbol from \r\n

			value.resize(std::stol(size, nullptr, 16));

			if (value.empty())
			{
				return;
			}

			chunksData.read(value.data(), value.size());

			chunksData.ignore(constants::crlf.size());

			std::string& chunk = isUtf8 ?
				chunks.emplace_back(json::utility::toUTF8JSON(value, CP_UTF8)) :
				chunks.emplace_back(std::move(value));

			chunksSize += chunk.size();
		}
	}

#ifdef __WITH_ZLIB__
	void HttpParser::parseDeflateEncoded(std::string_view httpMessage, bool isUtf8)
	{
		if (body.size())
		{
			std::string_view data(body.data(), body.size());

			body = isUtf8 ?
				json::utility::toUTF8JSON(decompress(data, -MAX_WBITS), CP_UTF8) :
				decompress(data, -MAX_WBITS);
		}
		else if (chunks.size())
		{
			std::vector<std::string> temp;

			temp.reserve(chunks.size());

			for (const std::string& chunk : chunks)
			{
				std::string_view data(chunk.data(), chunk.size());

				temp.emplace_back
				(
					isUtf8 ?
					json::utility::toUTF8JSON(decompress(data, -MAX_WBITS), CP_UTF8) :
					decompress(data, -MAX_WBITS)
				);
			}

			chunks = std::move(temp);
		}
	}

	void HttpParser::parseGzipEncoded(std::string_view httpMessage, bool isUtf8)
	{
		constexpr int32_t gzipHeader = 16;

		if (body.size())
		{
			std::string_view data(body.data(), body.size());

			body = isUtf8 ?
				json::utility::toUTF8JSON(decompress(data, MAX_WBITS + gzipHeader), CP_UTF8) :
				decompress(data, MAX_WBITS + gzipHeader);
		}
		else if (chunks.size())
		{
			std::vector<std::string> temp;

			temp.reserve(chunks.size());

			for (const std::string& chunk : chunks)
			{
				std::string_view data(chunk.data(), chunk.size());

				temp.emplace_back
				(
					isUtf8 ?
					json::utility::toUTF8JSON(decompress(data, MAX_WBITS + gzipHeader), CP_UTF8) :
					decompress(data, MAX_WBITS + gzipHeader)
				);
			}

			chunks = std::move(temp);
		}
	}
#endif

	HttpParser::HttpParser() :
		chunksSize(0),
		parsed(false)
	{

	}

	HttpParser::HttpParser(std::string_view httpMessage)
	{
		this->parse(httpMessage);
	}

	HttpParser::HttpParser(const std::vector<char>& httpMessage)
	{
		this->parse(std::string_view(httpMessage.data(), httpMessage.size()));
	}

	void HttpParser::parse(std::string_view httpMessage)
	{
		if (httpMessage.empty())
		{
			parsed = false;

			return;
		}

		parsed = true;

		size_t prevString = 0;
		size_t nextString = httpMessage.find('\r');

		if (nextString == std::string_view::npos)
		{
			throw std::runtime_error(std::format("Can't find next string: {}", httpMessage));
		}

		std::string_view firstString(httpMessage.data(), nextString);

		if (std::string_view temp = firstString.substr(0, firstString.find(' ')); temp.find("HTTP") == std::string_view::npos)
		{
			method = temp;

			if (methods.find(method) == methods.end())
			{
				throw exceptions::HttpParserException(std::format("Wrong method: {}", method));
			}
		}

		chunksSize = 0;

		rawData = httpMessage;

		if (method.empty())
		{
			ReadOnlyBuffer buffer(firstString);
			std::istringstream data;
			std::string responseCode;

			static_cast<std::ios&>(data).rdbuf(&buffer);

			data >> httpVersion >> responseCode >> response.second;

			response.first = std::stoi(responseCode);
		}
		else if (method != "CONNECT")
		{
			size_t startParameters = firstString.find('/');

			if (startParameters == std::string::npos)
			{
				throw exceptions::HttpParserException("Can't find /");
			}

			startParameters++;

			size_t endParameters = firstString.rfind(' ');

			if (endParameters == std::string_view::npos)
			{
				throw std::runtime_error(std::format("Can't find end parameters in: {}", firstString));
			}

			size_t httpStartIndex = firstString.find("HTTP");

			if (httpStartIndex == std::string_view::npos)
			{
				throw std::runtime_error(std::format("Can't find HTTP in: {}", firstString));
			}

			parameters = web::decodeUrl(std::string_view(firstString.begin() + startParameters, firstString.begin() + endParameters));
			httpVersion = std::string(firstString.begin() + httpStartIndex, firstString.end());

			if (size_t queryStart = firstString.find('?'); queryStart != std::string::npos)
			{
				this->parseQueryParameter(std::string_view(firstString.data() + queryStart + 1, firstString.data() + endParameters));
			}
		}
		else
		{
			size_t space = firstString.find(' ');

			if (space == std::string_view::npos)
			{
				throw std::runtime_error(std::format("Can't find first space in {}", firstString));
			}

			size_t lastSpace = firstString.rfind(' ');

			if (lastSpace == std::string_view::npos)
			{
				throw std::runtime_error(std::format("Can't find first last space in {}", firstString));
			}

			size_t httpStartIndex = firstString.find("HTTP");

			if (httpStartIndex == std::string_view::npos)
			{
				throw std::runtime_error(std::format("Can't find HTTP in: {}", firstString));
			}

			parameters = std::string(firstString.begin() + space + 1, firstString.begin() + lastSpace);
			httpVersion = std::string(firstString.begin() + httpStartIndex, firstString.end());
		}

		while (true)
		{
			prevString = nextString + constants::crlf.size();
			nextString = httpMessage.find('\r', prevString);

			if (prevString == nextString || nextString == std::string::npos)
			{
				break;
			}

			std::string_view next(httpMessage.data() + prevString, nextString - prevString);

			size_t colonIndex = next.find(':');

			if (colonIndex == std::string_view::npos)
			{
				throw std::runtime_error(std::format("Can't find ':' while parsing headers in {}", next));
			}

			size_t nonSpace = colonIndex + 1;
			std::string header(next.begin(), next.begin() + colonIndex);

			while (next.size() > nonSpace && isspace(next[nonSpace]))
			{
				nonSpace++;
			}

			std::string value(next.begin() + nonSpace, next.end());

			headers.try_emplace(std::move(header), std::move(value));
		}

		bool isUtf8 = httpMessage.find(utf8Encoded) != std::string::npos;

		if (auto it = headers.find(contentLengthHeader); it != headers.end())
		{
			if (isUtf8)
			{
				body = json::utility::toUTF8JSON(std::string_view(httpMessage.begin() + httpMessage.find(crlfcrlf) + crlfcrlf.size(), httpMessage.end()), CP_UTF8);
			}
			else
			{
				body = std::string(httpMessage.begin() + httpMessage.find(crlfcrlf) + crlfcrlf.size(), httpMessage.end());
			}
		}

		if (auto it = headers.find(transferEncodingHeader); it != headers.end())
		{
			constexpr auto calculateSize = []() -> size_t
				{
					size_t result = 1;

#ifdef __WITH_ZLIB__
					result += 2;
#endif

					return result;
				};

			constexpr std::array<std::pair<std::string_view, void (HttpParser::*)(std::string_view httpMessage, bool isUTF8)>, calculateSize()> transferTypeParsers =
			{
				std::make_pair(chunkEncoded, &HttpParser::parseChunkEncoded)
#ifdef __WITH_ZLIB__
				, std::make_pair(deflateEncoded, &HttpParser::parseDeflateEncoded),
				std::make_pair(gzipEncoded, &HttpParser::parseGzipEncoded)
#endif
			};

			bool called = false;

			for (const auto& [key, value] : transferTypeParsers)
			{
				if (it->second.find(key) != std::string::npos)
				{
					called = true;

					std::invoke(value, *this, httpMessage, isUtf8);
				}
			}

			if (!called)
			{
				throw exceptions::HttpParserException(std::format("Not supported transfer encoding: {}", it->second));
			}
		}

		this->parseContentType();
		this->parseCookies();
	}

	const std::string& HttpParser::getMethod() const
	{
		return method;
	}

	double HttpParser::getHTTPVersion() const
	{
		return std::stod(httpVersion.substr(5));
	}

	const std::string& HttpParser::getParameters() const
	{
		return parameters;
	}

	const std::unordered_map<std::string, std::string>& HttpParser::getQueryParameters() const
	{
		return queryParameters;
	}

	const std::pair<int, std::string>& HttpParser::getFullResponse() const
	{
		return response;
	}

	int HttpParser::getResponseCode() const
	{
		return response.first;
	}

	const std::string& HttpParser::getResponseMessage() const
	{
		return response.second;
	}

	const HeadersMap& HttpParser::getHeaders() const
	{
		return headers;
	}

	const std::string& HttpParser::getBody() const
	{
		return body;
	}

	const std::vector<std::string>& HttpParser::getChunks() const
	{
		return chunks;
	}

	const json::JsonParser& HttpParser::getJson() const
	{
		return jsonParser;
	}

	const std::string& HttpParser::getRawData() const
	{
		return rawData;
	}

	const std::vector<Multipart>& HttpParser::getMultiparts() const
	{
		return multiparts;
	}

	const std::unordered_map<std::string, std::string>& HttpParser::getCookies() const
	{
		return cookies;
	}

	HttpParser::operator bool() const
	{
		return parsed;
	}

	std::ostream& operator << (std::ostream& outputStream, const HttpParser& parser)
	{
		std::string result;

		if (parser.method.size())
		{
			if (parser.method != "CONNECT")
			{
				result += std::format("{} /{} {}", parser.method, parser.parameters, parser.httpVersion);
			}
			else
			{
				result += std::format("{} {} {}", parser.method, parser.parameters, parser.httpVersion);
			}
		}
		else
		{
			const auto& [code, message] = parser.getFullResponse();

			result += std::format("{} {} {}", parser.httpVersion, static_cast<int>(code), message);
		}

		result += constants::crlf;

		for (const auto& [header, value] : parser.headers)
		{
			result += std::format("{}: {}{}", header, value, constants::crlf);
		}

		if (parser.body.size())
		{
			result += std::format("{}{}", constants::crlf, parser.body);
		}
		else if (parser.chunks.size())
		{
			result += constants::crlf;

			for (const auto& chunk : parser.chunks)
			{
				result += std::format("{}{}{}", (std::ostringstream() << std::hex << chunk.size() << constants::crlf).str(), chunk, constants::crlf);
			}

			result += std::format("0{}", HttpParser::crlfcrlf);
		}

		if (!result.ends_with(HttpParser::crlfcrlf))
		{
			if (result.ends_with(constants::crlf))
			{
				result += constants::crlf;
			}
			else
			{
				result += HttpParser::crlfcrlf;
			}
		}

		return outputStream << result;
	}

	std::istream& operator >> (std::istream& inputStream, HttpParser& parser)
	{
		std::istreambuf_iterator<char> it(inputStream);
		std::string httpMessage(it, {});

		if (httpMessage.size())
		{
			parser.parse(httpMessage);
		}

		return inputStream;
	}
}

#ifdef __WITH_ZLIB__
std::string decompress(std::string_view input, int mode)
{
	constexpr size_t kib = 1024;
	constexpr size_t bufferSize = 4 * kib; // 4 KiB

	z_stream stream = {};

	if (inflateInit2(&stream, mode) != Z_OK)
	{
		throw std::runtime_error(std::format("Error in inflateInit2 with {}", mode));
	}

	try
	{
		int errorCode = 0;
		std::vector<uint8_t> buffer(bufferSize);
		std::string result;

		stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
		stream.avail_in = static_cast<uInt>(input.size());

		do
		{
			stream.next_out = buffer.data();
			stream.avail_out = static_cast<uInt>(buffer.size());

			errorCode = inflate(&stream, Z_NO_FLUSH);

			if (errorCode != Z_OK && errorCode != Z_STREAM_END)
			{
				throw std::runtime_error(zError(errorCode));
			}

			std::copy(buffer.begin(), buffer.begin() + stream.total_out, std::back_inserter(result));
		}
		while (errorCode != Z_STREAM_END);

		inflateEnd(&stream);

		return result;
	}
	catch (const std::exception&)
	{
		inflateEnd(&stream);

		throw;
	}
}
#endif
