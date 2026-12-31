// core/history_format and the cutting into lines of core/history_store: the files of the process history,
// which lie where every program of the user can write to them. An input is such a file.
#include "fuzz.h"

#include "core/history_store.h"

using namespace fuzz;

namespace {

struct Read {
    std::vector<ProcRecord> records;
    u64 rejected = 0;
    bool refused = false;
};
// Reads a file that arrives in pieces of a certain size.
Read read(std::string_view file, size_t most, size_t piece) {
    hist::Reader reader(most);
    reader.beginFile(hist::pieceKey(20261230, 1));
    hist::LineCutter lines(reader);
    for (size_t at = 0; at < file.size(); at += piece)
        lines.piece(file.substr(at, piece));
    Read r;
    r.refused = reader.fileRefused();
    r.rejected = reader.rejected();
    reader.finish(r.records, nullptr);
    return r;
}

std::string linesOf(const std::vector<ProcRecord>& records) {
    std::string all;
    for (const ProcRecord& r : records)
        all += hist::allLines(r);
    return all;
}

ProcRecord sample(u32 pid, u64 start) {
    ProcRecord r;
    r.pid = pid;
    r.start = start;
    r.id = recordId(start, pid);
    r.ppid = 17;
    r.parentStart = start - 5 * kFileTimeSecond;
    r.session = 1;
    r.exact = true;
    r.name = L"tool.exe";
    r.path = L"C:\\Folder\\tool.exe";
    r.commandLine = L"tool.exe\t--text \"a\nb\" \\\\ \u00E9\u20AC";
    r.user = L"MACHINE\\somebody";
    return r;
}

}   // namespace

std::vector<Seed> fuzz::seeds() {
    using samples::bytesOf;
    constexpr u64 kStart = 134'114'112'000'000'000;   // a day in December 2025
    const std::string header(hist::kFileHeader);
    ProcRecord ended = sample(4242, kStart), running = sample(4243, kStart + kFileTimeSecond),
               service = sample(4244, kStart + 2 * kFileTimeSecond);
    ended.endKind = EndKind::Exact;
    ended.end = kStart + 60 * kFileTimeSecond;
    ended.hasExitCode = true;
    ended.exitCode = 0xC0000005;
    ended.signer = L"Example";
    ended.sha256 = std::wstring(64, L'a');
    ended.sign = SignState{1};
    service.origin.described = true;
    service.origin.kind = OriginKind::Service;
    service.origin.name = L"Example";
    service.origin.target = {OriginEntry::Kind::Service, L"", L"Example"};
    service.endKind = EndKind::NotSeen;
    ProcRecord news;
    news.id = running.id;
    news.integrity = Integrity{3};
    news.path = L"D:\\elsewhere\\tool.exe";
    const std::string all =
        header + hist::allLines(ended) + hist::allLines(running) + hist::laterLine(news) + hist::allLines(service);
    std::vector<Seed> out{{"whole", bytesOf(all)}};
    out.push_back({"later-lines-first", bytesOf(header + hist::laterLine(news) + hist::endLine(ended) +
                                                hist::allLines(running) + hist::startLine(ended))});
    out.push_back({"twice", bytesOf(all + hist::allLines(ended) + hist::allLines(running))});
    out.push_back({"another-version", bytesOf("V\t2\n" + hist::allLines(ended))});
    out.push_back({"header-only", bytesOf(header)});
    out.push_back({"cut-short", bytesOf(all.substr(0, all.size() - 9))});
    out.push_back({"a-zero-in-a-text", bytesOf(header + "S\t1\t2" + std::string(1, '\0') + "\t3\n")});
    out.push_back({"odd-lines", bytesOf(header + "\n\t\nS\nE\t\t\t\t\t\nX\t1\nSS\t1\nA\t" + std::string(3000, '\t') +
                                        "\nE\tffffffffffffffffff\t99999999999999999999999\texact\t-1\n")});
    return out;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string_view file(reinterpret_cast<const char*>(data), size);
    const Read whole = read(file, 0, size + 1);
    if (whole.refused) require(whole.records.empty(), "records out of a file that is not in this version's form");
    // Where the pieces end that a file is read in makes no difference.
    const std::string lines = linesOf(whole.records);
    if (size < 4096) {
        const Read slow = read(file, 0, 7);
        require(slow.rejected == whole.rejected && linesOf(slow.records) == lines,
                "a file read in small pieces says something else");
    }
    // What is written down again is read as the same, with nothing to complain about.
    const Read again = read(std::string(hist::kFileHeader) + lines, 0, 4096);
    require(!again.rejected && linesOf(again.records) == lines, "a record that was read is not read back as it was");
    u64 last = 0;
    for (const ProcRecord& r : whole.records) {
        require(r.id == recordId(r.start, r.pid) && r.pid && r.start, "a record of no process");
        require(r.start >= last && (!r.end || r.end >= r.start),
                "records out of order, or one that ends before it begins");
        require(r.commandLine.size() <= hist::kCommandLineChars && r.path.size() <= hist::kPathChars &&
                    r.name.size() <= hist::kNameChars,
                "a text that is too long");
        last = r.start;
    }
    // With a limit, no more than that many of each kind stay.
    constexpr size_t kMost = 2;
    const Read few = read(file, kMost, size + 1);
    const auto ended =
        std::count_if(few.records.begin(), few.records.end(), [](const ProcRecord& r) { return r.isEnded(); });
    require(static_cast<size_t>(ended) <= kMost && few.records.size() - static_cast<size_t>(ended) <= kMost,
            "more records than were asked for");
    return 0;
}
