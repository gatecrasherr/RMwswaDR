#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <sstream>
#include <iomanip>
#include <cstdint>
#include <algorithm>
#include <filesystem>
#include <locale>
#include <codecvt>
#include <Windows.h>

constexpr size_t NEWLINE = 0x0A;
constexpr size_t TEXT_START = 0x9000;
constexpr size_t VOICE_START = 0x11000;

std::vector<uint8_t> readFile(const std::string& path) {
	std::ifstream f(path, std::ios::binary);

	return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {});
}

void writeFile(const std::string& path, const std::vector<uint8_t>& data) {
	std::ofstream f(path, std::ios::binary);
	f.write(reinterpret_cast<const char*>(data.data()), data.size());
}

std::string readText(const std::string& path) {
	std::ifstream f(path, std::ios::binary);
	std::stringstream ss;
	ss << f.rdbuf();

	return ss.str();
}

void writeText(const std::string& path, const std::string& text) {
	std::ofstream f(path, std::ios::binary);
	f.write(text.data(), text.size());
	f.flush();
}

static std::string SJBytesToUTF8(const uint8_t* bytes, size_t len){
	if (len == 0) return "";

	int utf16len = MultiByteToWideChar(932, 0, reinterpret_cast<LPCCH>(bytes), (int)len, nullptr, 0);
	std::wstring utf16str(utf16len, 0);
	MultiByteToWideChar(932, 0, reinterpret_cast<LPCCH>(bytes), (int)len, utf16str.data(), utf16len);

	int utf8len = WideCharToMultiByte(CP_UTF8, 0, utf16str.data(), utf16len, nullptr, 0, nullptr, nullptr);
	std::string utf8str(utf8len, '\0');
	WideCharToMultiByte(CP_UTF8, 0, utf16str.data(), utf16len, utf8str.data(), utf8len, nullptr, nullptr);

	return utf8str;
}

static std::vector<uint8_t> UTF8ToSJBytes(const std::string& str) {
	if (str.empty()) return {};

	int utf16len = MultiByteToWideChar(CP_UTF8, 0, str.data(), (int)str.size(), nullptr, 0);
	std::wstring utf16str(utf16len, 0);
	MultiByteToWideChar(CP_UTF8, 0, str.data(), (int)str.size(), utf16str.data(), utf16len);

	int sjislen = WideCharToMultiByte(932, 0, utf16str.data(), utf16len, nullptr, 0, nullptr, nullptr);
	std::vector<uint8_t> sjisbytes(sjislen);
	WideCharToMultiByte(932, 0, utf16str.data(), utf16len, reinterpret_cast<LPSTR>(sjisbytes.data()), sjislen, nullptr, nullptr);

	return sjisbytes;
}

double scoreText(const std::vector<uint8_t>& data, size_t textStart) {
	size_t fileLen = data.size();
	if (textStart >= fileLen)
		return 0.0;

	size_t ptrCount = textStart / 4;
	size_t sample = std::min<size_t>(2048, ptrCount);
	if(ptrCount == 0)
		return 0.0;

	std::vector<uint32_t> ptrs(sample);
	memcpy(ptrs.data(), data.data(), sample * 4);

	size_t valid = 0;
	uint32_t last = 0;

	for (auto p : ptrs) {
		if (p >= textStart && p < fileLen && p >= last) {
			valid++;
			last = p;
		}
		else
			break;
	}

	return static_cast<double>(valid) / sample;
}

size_t detectText(const std::vector<uint8_t>& data) {
	std::vector<size_t> candidates = { TEXT_START, VOICE_START };
	double bestScore = 0.0;
	size_t best = candidates[0];

	for (auto c : candidates) {
		double s = scoreText(data, c);
		if (s > bestScore) {
			bestScore = s;
			best = c;
		}
	}

	if (std::abs((int)(best - TEXT_START)) < 512 && bestScore < 0.4)
		return VOICE_START;

	return best;
}

std::vector<uint8_t> SJEncodeString(const std::string& utf8text) {
	std::vector<uint8_t> out;
	size_t start = 0;

	for (;;) {
		size_t pos = utf8text.find('\n', start);
		std::string chunk = (pos == std::string::npos) ? utf8text.substr(start) : utf8text.substr(start, pos - start);

		std::vector<uint8_t> sjbytes = UTF8ToSJBytes(chunk);
		out.insert(out.end(), sjbytes.begin(), sjbytes.end());

		if (pos == std::string::npos)
			break;

		out.push_back(static_cast<uint8_t>(NEWLINE));
		start = pos + 1;
	}

	out.push_back(0x00);
	return out;
}

void extract(const std::string& binPath, const std::string& textOut, const std::string& metaOut, size_t textStart = 0) {
	auto data = readFile(binPath);
	if (textStart == 0)
		textStart = detectText(data);

	size_t fileLen = data.size();
	std::string outText;
	size_t i = textStart;
	size_t idx = 0;

	while (i < fileLen) {
		size_t j = std::find(data.begin() + i, data.end(), 0x00) - data.begin();

		if (j >= fileLen)
			break;

		std::string utf8 = SJBytesToUTF8(&data[i], j - i);

		outText += "[ID " + std::to_string(idx) + "] (max " + std::to_string((j+1) - i) + " bytes inc. NUL)\n";
		outText += utf8 + "\n";
		outText += "[END]\n\n";

		i = j + 1;
		idx++;
	}

	writeText(textOut, outText);
	std::ofstream metaF(metaOut);
	metaF << textStart << " " << idx;

	std::cout << "Extracted " << idx << " strings\n";
}

void repack(const std::string& textPath, const std::string& metaPath, const std::string& outPath) {
	std::ifstream metaF(metaPath);
	size_t textStart = 0;
	size_t stringCount = 0;
	metaF >> textStart >> stringCount;

	auto content = readText(textPath);
	std::vector<std::pair<int, std::string>> blocks;
	std::istringstream ss(content);
	std::string line;
	std::string cur;
	int curId = -1;

	while (std::getline(ss, line)) {
		if (line.rfind("[ID", 0) == 0) {
			if (curId != -1)
				blocks.push_back({ curId, cur });
			size_t endBracket = line.find(']');
			int id = std::stoi(line.substr(4, endBracket - 4));
			curId = id;
			cur.clear();
		}
		else if (line == "[END]") {
			if (curId != -1) {
				if (!cur.empty() && cur.back() == '\n')
					cur.pop_back();
				blocks.push_back({ curId, cur });
				curId = -1;
				cur.clear();
			}
		}
		else if (curId != -1) {
			cur += line;
			cur += '\n';
		}
	}

	if (curId != -1) {
		if (!cur.empty() && cur.back() == '\n')
			cur.pop_back();
		blocks.push_back({ curId, cur });
	}

	size_t ptrCount = textStart / 4;
	std::vector<uint32_t> offsets(ptrCount, 0);
	size_t currentOffset = textStart;
	std::vector<uint8_t> blob;

	std::sort(blocks.begin(), blocks.end(), [](const auto& a, const auto& b) {
		return a.first < b.first;
	});

	for (auto& [id, txt] : blocks) {
		if ((size_t)id >= ptrCount)
			break;

		offsets[id] = static_cast<uint32_t>(currentOffset);
		auto enc = SJEncodeString(txt);
		blob.insert(blob.end(), enc.begin(), enc.end());
		currentOffset = textStart + blob.size();
	}

	for (size_t i = 0; i < ptrCount; i++) {
		if (offsets[i] == 0)
			offsets[i] = static_cast<uint32_t>(textStart);
	}

	uint32_t last = offsets[ptrCount - 1];
	for (size_t i = 0; i < ptrCount; i++) {
		if (offsets[i] == 0)
			offsets[i] = last;
	}

	std::vector<uint8_t> header(ptrCount * 4);
	memcpy(header.data(), offsets.data(), header.size());

	std::vector<uint8_t> out;
	out.insert(out.end(), header.begin(), header.end());
	out.insert(out.end(), blob.begin(), blob.end());

	writeFile(outPath, out);
	std::cout << "Repacked " << blocks.size() << " strings\n";
}

void verify(const std::string& binPath, const std::string& metaPath) {
	auto data = readFile(binPath);
	std::ifstream metaF(metaPath);
	size_t textStart = 0;
	size_t stringCount = 0;
	metaF >> textStart >> stringCount;

	size_t ptrCount = textStart / 4;
	bool ok = true;

	for (size_t i = 0; i < ptrCount; ++i) {
		uint32_t off;
		memcpy(&off, &data[i * 4], 4);

		if (off < textStart || off >= data.size()) {
			std::cout << "Pointer: " << i << " out of range 0x" << std::hex << off << std::dec << "\n";
			ok = false;
		}
	}

	std::cout << (ok ? "OK\n" : "ERR\n");
}

int main(int argc, char** argv) {
	if (argc < 2) {
		std::cout << "Usage:\n"
			<< "	RMwswaDR.exe extract in.bin out.txt meta.txt\n"
			<< "	RMwswaDR.exe repack  in.txt meta.txt out.bin\n"
			<< "	RMwswaDR.exe verify  in.bin meta.txt\n";
		return 0;
	}

	std::string mode = argv[1];

	if (mode == "extract" && argc == 5)
		extract(argv[2], argv[3], argv[4]);
	else if (mode == "repack" && argc == 5)
		repack(argv[2], argv[3], argv[4]);
	else if (mode == "verify" && argc == 4)
		verify(argv[2], argv[3]);
	else
		std::cout << "Invalid arguments.\n";
}