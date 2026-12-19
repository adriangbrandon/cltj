/*
 * test-single-triple.cpp
 *
 * Tests for indexes built in bulk from a single triple (and from two, as a regression check): helper::sym_root
 * and helper::sym_level read an uninitialized value with one triple. Checks the 5 indexes (compact_ltj,
 * uncompact_ltj, compact_ltj_metatrie, compact_dyn_ltj, compact_ltj_metatrie_dyn) against a naive evaluator with
 * veo_adaptive and veo_simple, and for the dynamic ones the updates (insert, remove, test_exists) and
 * serialize/load after the bulk load. Self-contained, fixed seed. Returns != 0 if any check fails.
 * No query repeats a variable inside a pattern (precondition of the algorithm).
 */

#include <iostream>
#include <random>
#include <set>
#include <map>
#include <string>
#include <sstream>
#include <api/cltj_ids.hpp>

using namespace std;

static const uint32_t SEED = 42;
static uint64_t n_ok = 0, n_fail = 0;

static void check(bool cond, const std::string &what) {
    if (cond) ++n_ok; else ++n_fail;
    std::cout << (cond ? "OK   " : "FAIL ") << what << std::endl;
}

typedef std::vector<cltj::spo_triple> data_type;
typedef std::vector<ltj::triple_pattern> query_type;

//Naive evaluator (see test-subtree-size)
static uint64_t naive_rec(const query_type &q, size_t i, const data_type &D, std::vector<uint64_t> &bind) {
    if (i == q.size()) return 1;
    uint64_t cnt = 0;
    const ltj::triple_pattern &tp = q[i];
    for (const auto &t : D) {
        const bool isv[3] = {tp.s_is_variable(), tp.p_is_variable(), tp.o_is_variable()};
        const uint64_t val[3] = {tp.term_s.value, tp.term_p.value, tp.term_o.value};
        std::vector<uint64_t> assigned;
        bool ok = true;
        for (int k = 0; k < 3 && ok; ++k) {
            if (!isv[k]) ok = (t[k] == val[k]);
            else if (bind[val[k]] == 0) { bind[val[k]] = t[k]; assigned.push_back(val[k]); }
            else ok = (bind[val[k]] == t[k]);
        }
        if (ok) cnt += naive_rec(q, i + 1, D, bind);
        for (auto a : assigned) bind[a] = 0;
    }
    return cnt;
}

static uint64_t naive_count(const query_type &q, const data_type &D) {
    std::vector<uint64_t> bind(256, 0);
    return naive_rec(q, 0, D, bind);
}

//Accumulates comparisons of a group, printing only the first mismatches
struct group {
    uint64_t total = 0, bad = 0;
    void compare(uint64_t got, uint64_t expected, const std::string &ctx) {
        if (got == UINT64_MAX) return; //not available
        ++total;
        if (got != expected) {
            if (++bad <= 3) std::cout << "  " << ctx << ": got " << got << " expected " << expected << std::endl;
        }
    }
    void report(const std::string &what) const {
        check(total > 0 && bad == 0, what + " (" + std::to_string(total - bad) + "/" + std::to_string(total)
                                     + " comparisons)");
    }
};

static std::string tstr(const cltj::spo_triple &t) {
    return "(" + std::to_string(t[0]) + "," + std::to_string(t[1]) + "," + std::to_string(t[2]) + ")";
}

//Queries built from the constants of triple t: the 8 constant/variable combinations (hits), the 7 with some
//constant (misses: every constant is shifted) and some joins of two patterns
static std::vector<std::string> make_queries(const cltj::spo_triple &t) {
    std::vector<std::string> Q;
    const char *var[3] = {"?x", "?y", "?z"};
    for (int shift = 0; shift < 2; ++shift) {
        for (int mask = 0; mask < 8; ++mask) { //bit k set: component k is a constant
            if (mask == 0 && shift == 1) continue;
            std::string s;
            for (int k = 0; k < 3; ++k) {
                if (k) s += " ";
                s += (mask >> k & 1) ? std::to_string(t[k] + (shift ? 7 : 0)) : var[k];
            }
            Q.push_back(s);
        }
    }
    const std::string S = std::to_string(t[0]), P = std::to_string(t[1]), O = std::to_string(t[2]);
    Q.push_back("?x " + P + " ?y . ?x ?q ?z");
    Q.push_back("?x ?p " + O + " . ?x ?q ?z");
    Q.push_back(S + " ?p ?y . ?z ?p ?y");
    Q.push_back("?x " + P + " ?y . ?y " + P + " ?z");
    Q.push_back("?x ?p ?y . ?y ?q ?z");
    Q.push_back("?x " + P + " ?y . ?z " + P + " ?y");
    return Q;
}

//Results of the algorithm (limit 0) vs naive for all the queries, with both VEOs
template<class Index, class It>
static void run_queries(group &g, Index &index, const data_type &D, const cltj::spo_triple &t, const std::string &ctx) {
    typedef ltj::veo::veo_adaptive<It, ltj::util::trait_size> VA;
    typedef ltj::veo::veo_simple<It, ltj::util::trait_size> VS;
    for (const std::string &qs : make_queries(t)) {
        query_type q = ::util::rdf::ids::get_query(qs);
        const uint64_t expected = naive_count(q, D);
        {
            typedef ltj::ltj_algorithm<It, VA> alg;
            ::util::results_collector<typename alg::tuple_type> res;
            alg a(&q, &index);
            a.join(res, 0, 600);
            g.compare(res.size(), expected, ctx + " adaptive '" + qs + "'");
        }
        {
            typedef ltj::ltj_algorithm<It, VS> alg;
            ::util::results_collector<typename alg::tuple_type> res;
            alg a(&q, &index);
            a.join(res, 0, 600);
            g.compare(res.size(), expected, ctx + " simple '" + qs + "'");
        }
    }
}

//Case 1 and 5: static (and dynamic) bulk load of a small dataset
template<class Index, class It>
static void case_bulk(const std::string &name, const data_type &D) {
    data_type D0 = D;
    Index index(D0);
    group g;
    run_queries<Index, It>(g, index, D, D[0], name);
    g.report(name + " bulk of " + std::to_string(D.size()) + " triple(s): results == naive");
}

static data_type random_triples(std::mt19937 &gen, uint32_t n, std::set<cltj::spo_triple> &S) {
    std::uniform_int_distribution<uint32_t> ent(1, 30), pred(1, 4);
    data_type R;
    while (R.size() < n) {
        cltj::spo_triple t = {{ent(gen), pred(gen), ent(gen)}};
        if (S.count(t)) continue;
        R.push_back(t);
        S.insert(t);
    }
    return R;
}

static data_type vec(const std::set<cltj::spo_triple> &S) { return data_type(S.begin(), S.end()); }

//Number of triples (only compact_dyn_ltj exposes it; the metatrie one returns the expected value so the check is skipped)
static uint64_t n_triples_of(const cltj::compact_dyn_ltj &i) { return i.n_triples; }
static uint64_t n_triples_of(const cltj::compact_ltj_metatrie_dyn &) { return UINT64_MAX; }

//mode 0: constructor from a vector, 1: constructor from iterators
template<class Index>
static Index make_bulk(const data_type &D, int mode) {
    data_type D0 = D;
    if (mode == 0) return Index(D0);
    return Index(D0.begin(), D0.end());
}

template<class Index>
static void check_exists(group &g, Index &index, const std::set<cltj::spo_triple> &S, bool is_dyn_spo,
                         const std::string &ctx) {
    Index ref; //equivalent index built with insertions
    for (const auto &t : S) ref.insert(t);
    for (const auto &t : S) {
        cltj::spo_triple a = t, b = t;
        const uint64_t got = index.test_exists(a), expected = ref.test_exists(b);
        g.compare(got, expected, ctx + " test_exists" + tstr(t));
        if (is_dyn_spo) g.compare(got, 6, ctx + " test_exists==6 " + tstr(t));
    }
    for (const auto &t : S) { //triples that (probably) are not there
        cltj::spo_triple a = {{t[0], t[1], t[2] + 31}}, b = a;
        if (S.count(a)) continue;
        g.compare(index.test_exists(a), ref.test_exists(b), ctx + " test_exists absent " + tstr(a));
    }
}

//Cases 2, 3 and 4: updates after the bulk load of a single triple
template<class Index, class It>
static void case_dyn(const std::string &name, bool is_dyn_spo, const cltj::spo_triple &t0) {
    for (int mode = 0; mode < 2; ++mode) {
        const std::string ctx = name + (mode == 0 ? " vec" : " iter") + " " + tstr(t0);
        std::mt19937 gen(SEED + mode);
        //case 2: insertions, existence, queries, removal of all and insertion again
        {
            group g;
            std::set<cltj::spo_triple> S = {t0};
            Index index = make_bulk<Index>(data_type{t0}, mode);
            g.compare(n_triples_of(index), 1, ctx + " n_triples after bulk");
            g.compare(index.insert(t0), false, ctx + " reinsertion of the bulk triple");
            run_queries<Index, It>(g, index, vec(S), t0, ctx + " after bulk");
            for (const auto &t : random_triples(gen, 100, S)) {
                g.compare(index.insert(t), true, ctx + " insert new " + tstr(t));
            }
            for (const auto &t : vec(S)) g.compare(index.insert(t), false, ctx + " insert dup " + tstr(t));
            g.compare(n_triples_of(index), S.size(), ctx + " n_triples after insertions");
            run_queries<Index, It>(g, index, vec(S), t0, ctx + " after inserts");
            check_exists<Index>(g, index, S, is_dyn_spo, ctx);
            for (const auto &t : vec(S)) g.compare(index.remove(t), true, ctx + " remove " + tstr(t));
            g.compare(n_triples_of(index), 0, ctx + " n_triples after removing all");
            S.clear();
            //queries on an empty dynamic index crash (also on a default-constructed one): not covered here
            S.insert(t0);
            for (const auto &t : random_triples(gen, 40, S)) g.compare(index.insert(t), true, ctx + " reinsert " + tstr(t));
            g.compare(index.insert(t0), true, ctx + " insert t0 again");
            run_queries<Index, It>(g, index, vec(S), t0, ctx + " after reinserting");
            g.report(ctx + " case 2: bulk of 1 + updates == naive");
        }
        //case 3: remove the only triple, then use the index
        {
            group g;
            std::set<cltj::spo_triple> S;
            Index index = make_bulk<Index>(data_type{t0}, mode);
            g.compare(index.remove(t0), true, ctx + " remove the bulk triple");
            g.compare(n_triples_of(index), 0, ctx + " n_triples after remove");
            cltj::spo_triple a = t0;
            g.compare(index.test_exists(a), 0, ctx + " test_exists on empty index");
            for (const auto &t : random_triples(gen, 50, S)) g.compare(index.insert(t), true, ctx + " insert " + tstr(t));
            run_queries<Index, It>(g, index, vec(S), t0, ctx + " after inserts on empty");
            g.report(ctx + " case 3: bulk of 1, remove, insert == naive");
        }
        //case 4: serialize/load after the bulk
        {
            group g;
            std::set<cltj::spo_triple> S = {t0};
            Index index = make_bulk<Index>(data_type{t0}, mode);
            std::stringstream ss;
            index.serialize(ss);
            Index loaded;
            loaded.load(ss);
            g.compare(n_triples_of(loaded), 1, ctx + " n_triples after load");
            run_queries<Index, It>(g, loaded, vec(S), t0, ctx + " loaded");
            g.compare(loaded.insert(t0), false, ctx + " loaded: reinsertion of the bulk triple");
            for (const auto &t : random_triples(gen, 50, S)) g.compare(loaded.insert(t), true, ctx + " loaded: insert " + tstr(t));
            run_queries<Index, It>(g, loaded, vec(S), t0, ctx + " loaded + inserts");
            g.report(ctx + " case 4: bulk of 1, serialize/load, insert == naive");
        }
    }
}

int main() {
    std::cout << "seed = " << SEED << std::endl;
    typedef cltj::compact_ltj lite_index;
    typedef cltj::uncompact_ltj ulite_index;
    typedef cltj::compact_ltj_metatrie meta_index;
    typedef cltj::compact_dyn_ltj dyn_index;
    typedef cltj::compact_ltj_metatrie_dyn metadyn_index;
    typedef ltj::ltj_iterator_lite<lite_index, uint8_t, uint64_t> it_lite;
    typedef ltj::ltj_iterator_lite<ulite_index, uint8_t, uint64_t> it_ulite;
    typedef ltj::ltj_iterator_metatrie<meta_index, uint8_t, uint64_t> it_meta;
    typedef ltj::ltj_iterator_dyn<dyn_index, uint8_t, uint64_t> it_dyn;
    typedef ltj::ltj_iterator_metatrie_dyn<metadyn_index, uint8_t, uint64_t> it_metadyn;

    const cltj::spo_triple singles[5] = {{{1, 1, 2}}, {{1, 1, 1}}, {{5, 1, 5}}, {{1000, 1, 3}}, {{3, 1, 1000}}};
    std::vector<data_type> datasets;
    for (const auto &t : singles) datasets.push_back(data_type{t});
    //n = 2 (regression)
    datasets.push_back(data_type{{{1, 1, 2}}, {{2, 2, 1}}});
    datasets.push_back(data_type{{{1, 1, 2}}, {{1, 1, 3}}});
    datasets.push_back(data_type{{{3, 1, 1000}}, {{1000, 1, 3}}});

    for (const auto &D : datasets) {
        const std::string d = std::to_string(D.size()) + "x" + tstr(D[0]);
        case_bulk<lite_index, it_lite>("compact_ltj/" + d, D);
        case_bulk<ulite_index, it_ulite>("uncompact_ltj/" + d, D);
        case_bulk<meta_index, it_meta>("compact_ltj_metatrie/" + d, D);
        case_bulk<dyn_index, it_dyn>("compact_dyn_ltj/" + d, D);
        case_bulk<metadyn_index, it_metadyn>("compact_ltj_metatrie_dyn/" + d, D);
    }
    for (const auto &t : singles) {
        case_dyn<dyn_index, it_dyn>("compact_dyn_ltj", true, t);
        case_dyn<metadyn_index, it_metadyn>("compact_ltj_metatrie_dyn", false, t);
    }

    std::cout << n_ok << " checks OK, " << n_fail << " FAIL" << std::endl;
    return n_fail == 0 ? 0 : 1;
}
