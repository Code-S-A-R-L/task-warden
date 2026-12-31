// The filter box of the Processes page: what is typed there, read once, and asked of every process.
//
//   chrome               words that occur anywhere: name, command line, user, window title, service ...
//   user:system          ... or in one place
//   cpu>5 mem>200m       figures, each with the units that make sense for it
//   is:elevated          states
//   -word                everything but
//   "-k netsvcs"         exactly this text, whatever it looks like
//
// All terms must hold. The filter decides which processes "select all" takes and what is then ended,
// so a term that cannot be understood is not ignored: such a filter matches nothing and says why.
#pragma once

#include "views/proc_columns.h"

namespace app {

struct FilterWord;   // views/grid_util.h

// Where the filter and the list get what is known about program files.
class FileFactsSource {
public:
    virtual ~FileFactsSource() = default;
    // Description, company, version, and who signed it. Good until the next return to the message loop.
    virtual const FileFacts& facts(const tw::ProcIdentity& id) = 0;
};

class ProcFilter {
public:
    ProcFilter() = default;
    explicit ProcFilter(std::wstring_view typed);

    bool empty() const { return terms_.empty() && problem_.empty(); }
    // What could not be understood, as a sentence; empty when all of it was.
    const std::wstring& problem() const { return problem_; }
    // `now`: the time of the sample (FILETIME).
    bool matches(const ListedProcess& p, u64 now, FileFactsSource& files) const;

    // The words the filter knows, for the user to read.
    static std::wstring help();

private:
    struct Term {
        enum class Kind : u8 { Anywhere, Place, Figure, State };
        Kind kind = Kind::Anywhere;
        bool exclude = false;
        size_t entry = 0;        // which place, figure or state: an index into the table of that kind
        std::wstring text;       // Anywhere, Place
        bool isNumber = false;   // `text` is a whole number, which `number` holds: for process ids
        u32 number = 0;
        // Figure: the range the figure must lie in, with or without its ends.
        double low = 0, high = 0;
        bool withLow = false, withHigh = false;
    };
    bool read(const FilterWord& typed);
    bool readFigure(Term& term, std::wstring_view word, size_t op);
    bool holds(const Term& t, const ListedProcess& p, u64 now, FileFactsSource& files, const FileFacts*& facts) const;

    std::vector<Term> terms_;
    std::wstring problem_;
};

}   // namespace app
