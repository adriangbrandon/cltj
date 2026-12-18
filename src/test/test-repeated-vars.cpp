/*
 * test-repeated-vars.cpp
 *
 * Tests for patterns with a repeated variable (?x ?p ?x, ?x ?x ?y, ?x ?x ?x...). The solutions given by the
 * algorithm (as a multiset of variable->value) are compared with a naive evaluator in the five indexes, with
 * both VEOs, both traits and join/join_v2; with limits; in the dynamic indexes after inserting and removing
 * loops; and in the RDF API (only subject=object is supported there, a variable repeated with the predicate
 * is an error). Returns != 0 if any check fails.
 */

#include <iostream>
#include <random>
#include <set>
#include <map>
#include <array>
#include <algorithm>
#include <functional>
#include <sstream>
#include <chrono>
#include <string>
#include <api/cltj_ids.hpp>
#include <api/cltj_rdf.hpp>

using namespace std;

static const uint32_t SEED = 20261217;
static const uint64_t NAIVE_BUDGET = 3000000;   //visited partial matches per query
static const uint64_t NAIVE_MAX_SOL = 3000;     //queries with more solutions are discarded
static const uint32_t N_ENT = 12, N_PRED = 4;   //s/o ids 1..12 and p ids 1..4 overlap on purpose
static uint64_t n_ok = 0, n_fail = 0;

static void check(bool cond, const std::string &what) {
    if (cond) ++n_ok; else ++n_fail;
    std::cout << (cond ? "OK   " : "FAIL ") << what << std::endl;
}

typedef std::vector<cltj::spo_triple> data_type;
typedef std::vector<ltj::triple_pattern> query_type;
typedef std::array<uint64_t, 8> row_type;       //value of each (sorted) variable of the query
typedef std::array<int, 256> col_type;          //variable id -> column of the row (-1: not in the query)

struct qcase {
    std::string name;
    query_type q;
    col_type col;
    uint64_t nv = 0;
    std::vector<row_type> expected;             //sorted
};

//---------------------------------------------------------------------------------------------------------------
// Naive evaluator
//---------------------------------------------------------------------------------------------------------------

struct naive_state {
    const data_type *D;
    const query_type *q;
    std::vector<uint64_t> bind;
    std::vector<uint64_t> vars;
    std::vector<row_type> rows;
    uint64_t visited = 0;
    bool aborted = false;
    uint64_t max_sol;
};

static void naive_rec(naive_state &st, size_t i) {
    if (st.aborted) return;
    if (i == st.q->size()) {
        row_type r;
        r.fill(0);
        for (size_t k = 0; k < st.vars.size(); ++k) r[k] = st.bind[st.vars[k]];
        st.rows.push_back(r);
        if (st.rows.size() > st.max_sol) st.aborted = true;
        return;
    }
    const ltj::triple_pattern &tp = (*st.q)[i];
    const bool isv[3] = {tp.s_is_variable(), tp.p_is_variable(), tp.o_is_variable()};
    const uint64_t val[3] = {tp.term_s.value, tp.term_p.value, tp.term_o.value};
    for (const auto &t : *st.D) {
        if (++st.visited > NAIVE_BUDGET) { st.aborted = true; return; }
        uint64_t assigned[3];
        size_t na = 0;
        bool ok = true;
        for (int k = 0; k < 3 && ok; ++k) {
            if (!isv[k]) ok = (t[k] == val[k]);
            else if (st.bind[val[k]] == 0) { st.bind[val[k]] = t[k]; assigned[na++] = val[k]; }
            else ok = (st.bind[val[k]] == t[k]);
        }
        if (ok) naive_rec(st, i + 1);
        for (size_t k = 0; k < na; ++k) st.bind[assigned[k]] = 0;
        if (st.aborted) return;
    }
}

//Returns false if the query is too expensive for the naive evaluator
static bool make_case(const std::string &name, const query_type &q, const data_type &D, qcase &c, uint64_t max_sol) {
    naive_state st;
    st.D = &D;
    st.q = &q;
    st.bind.assign(256, 0);
    st.max_sol = max_sol;
    std::set<uint64_t> vs;
    for (const auto &tp : q) {
        if (tp.s_is_variable()) vs.insert(tp.term_s.value);
        if (tp.p_is_variable()) vs.insert(tp.term_p.value);
        if (tp.o_is_variable()) vs.insert(tp.term_o.value);
    }
    st.vars.assign(vs.begin(), vs.end());
    naive_rec(st, 0);
    if (st.aborted) return false;
    c.name = name;
    c.q = q;
    c.col.fill(-1);
    for (size_t k = 0; k < st.vars.size(); ++k) c.col[st.vars[k]] = (int) k;
    c.nv = st.vars.size();
    c.expected = st.rows;
    std::sort(c.expected.begin(), c.expected.end());
    return true;
}

//---------------------------------------------------------------------------------------------------------------
// Result sinks
//---------------------------------------------------------------------------------------------------------------

struct id_sink {
    const qcase *c;
    std::vector<row_type> rows;
    bool malformed = false;
    explicit id_sink(const qcase *c_) : c(c_) {}
    template<class Tuple>
    void add(const Tuple &t) {
        row_type r;
        r.fill(0);
        if (t.size() != c->nv) malformed = true;
        for (const auto &kv : t) {
            if (c->col[kv.first] < 0) { malformed = true; continue; }
            r[c->col[kv.first]] = kv.second;
        }
        rows.push_back(r);
    }
    uint64_t size() const { return rows.size(); }
};

//Strings like "s5" or "p3" -> 5, 3 (the position in the tuple is the id of the variable)
struct str_sink {
    const qcase *c;
    std::vector<row_type> rows;
    bool malformed = false;
    explicit str_sink(const qcase *c_) : c(c_) {}
    template<class Tuple>
    void add(const Tuple &t) {
        row_type r;
        r.fill(0);
        if (t.size() != c->nv) malformed = true;
        for (size_t v = 0; v < t.size(); ++v) {
            if (c->col[v] < 0 || t[v].size() < 2) { malformed = true; continue; }
            r[c->col[v]] = std::stoull(t[v].substr(1));
        }
        rows.push_back(r);
    }
    uint64_t size() const { return rows.size(); }
};

//---------------------------------------------------------------------------------------------------------------
// Data and queries
//---------------------------------------------------------------------------------------------------------------

//Triples are unique and every predicate 1..n_pred appears (required by the static indexes)
static data_type gen_random(std::mt19937 &gen, uint32_t n_triples, bool no_loops) {
    std::set<cltj::spo_triple> S;
    std::uniform_int_distribution<uint32_t> ent(1, N_ENT);
    for (uint32_t p = 1; p <= N_PRED; ++p) {
        uint32_t s = ent(gen), o = ent(gen);
        if (no_loops && s == o) o = s % N_ENT + 1;
        S.insert({{s, p, o}});
    }
    while (S.size() < n_triples) {
        uint32_t s = ent(gen), p = std::uniform_int_distribution<uint32_t>(1, N_PRED)(gen), o = ent(gen);
        if (no_loops && s == o) continue;
        S.insert({{s, p, o}});
    }
    return data_type(S.begin(), S.end());
}

static data_type gen_all_loops(std::mt19937 &gen) {
    std::set<cltj::spo_triple> S;
    std::bernoulli_distribution b(0.7);
    for (uint32_t p = 1; p <= N_PRED; ++p) {
        S.insert({{p, p, p}}); //s=p=o and at least one per predicate
        for (uint32_t e = 1; e <= N_ENT; ++e) if (b(gen)) S.insert({{e, p, e}});
    }
    return data_type(S.begin(), S.end());
}

static const char *FIXED[] = {
    "?x ?p ?x", "?x 1 ?x", "?x ?x ?y", "?y ?x ?x", "?x ?x ?x", "1 ?x ?x", "?x ?x 1",
    "?x ?p ?x . ?x ?q ?y", "?x ?p ?y . ?y ?q ?y", "?x ?p ?x . ?y ?p ?y", "?x 1 ?x . ?x 2 ?x",
    "?a 1 ?b . ?b 1 ?c . ?c 1 ?a . ?a 1 ?a", "?a ?p ?b . ?b ?p ?c . ?c ?p ?c",
    "3 ?x ?x", "?x ?x 3", "?x 20 ?x", "?x ?y ?x . ?y ?x ?y", "?x ?p ?x . ?p ?q ?p", "?x ?p ?p . ?p ?p ?y",
    "?x ?x ?x . ?x 1 ?y"
};

//Patterns built by hand using the highest variable ids (255 and 254, 253 are the internal ones of the iterators)
static void hand_built(std::vector<std::pair<std::string, query_type>> &out) {
    ltj::triple_pattern t;
    query_type q;
    t.var_s(255); t.var_p(0); t.var_o(255);
    out.push_back({"hand ?v255 ?v0 ?v255", {t}});
    t.var_s(255); t.var_p(254); t.var_o(255);
    out.push_back({"hand ?v255 ?v254 ?v255", {t}});
    t.var_s(255); t.var_p(255); t.var_o(255);
    out.push_back({"hand ?v255 ?v255 ?v255", {t}});
    t.var_s(254); t.var_p(255); t.var_o(255);
    out.push_back({"hand ?v254 ?v255 ?v255", {t}});
    t.var_s(255); t.var_p(255); t.var_o(253);
    out.push_back({"hand ?v255 ?v255 ?v253", {t}});
    ltj::triple_pattern t1, t2;
    t1.var_s(255); t1.var_p(254); t1.var_o(255);
    t2.var_s(255); t2.const_p(1); t2.var_o(253);
    out.push_back({"hand ?v255 ?v254 ?v255 . ?v255 1 ?v253", {t1, t2}});
    t1.var_s(253); t1.var_p(255); t1.var_o(253);
    t2.var_s(254); t2.var_p(255); t2.var_o(254);
    out.push_back({"hand ?v253 ?v255 ?v253 . ?v254 ?v255 ?v254", {t1, t2}});
}

static std::string rnd_query(std::mt19937 &gen) {
    std::uniform_int_distribution<int> pct(0, 99);
    const int npat = 1 + gen() % 4, nvars = 1 + gen() % 6;
    std::string s;
    for (int i = 0; i < npat; ++i) {
        std::string pat[3];
        bool anyvar = false;
        for (int k = 0; k < 3; ++k) {
            if (pct(gen) < (k == 1 ? 50 : 60)) {
                pat[k] = std::string("?") + (char) ('a' + gen() % nvars);
                anyvar = true;
            } else if (k == 1) {
                pat[k] = std::to_string(pct(gen) < 90 ? 1 + gen() % N_PRED : 7); //7 does not exist
            } else {
                pat[k] = std::to_string(pct(gen) < 90 ? 1 + gen() % N_ENT : 20); //20 does not exist
            }
        }
        if (!anyvar) pat[gen() % 3] = std::string("?") + (char) ('a' + gen() % nvars);
        if (i) s += " . ";
        s += pat[0] + " " + pat[1] + " " + pat[2];
    }
    return s;
}

static std::vector<qcase> make_cases(std::mt19937 &gen, const data_type &D, uint32_t n_random) {
    std::vector<qcase> cases;
    qcase c;
    for (const char *qs : FIXED) {
        if (make_case(qs, ::util::rdf::ids::get_query(qs), D, c, 1ULL << 40)) cases.push_back(c);
    }
    std::vector<std::pair<std::string, query_type>> hb;
    hand_built(hb);
    for (auto &h : hb) {
        if (make_case(h.first, h.second, D, c, 1ULL << 40)) cases.push_back(c);
    }
    uint32_t kept = 0, attempts = 0, with_rep = 0, nonempty = 0;
    while (kept < n_random && attempts++ < 20 * n_random) {
        std::string qs = rnd_query(gen);
        query_type q = ::util::rdf::ids::get_query(qs);
        if (!make_case(qs, q, D, c, NAIVE_MAX_SOL)) continue;
        cases.push_back(c);
        ++kept;
        nonempty += !c.expected.empty();
        bool rep = false;
        for (const auto &tp : q) {
            if (tp.s_is_variable() && tp.o_is_variable() && tp.term_s.value == tp.term_o.value) rep = true;
            if (tp.s_is_variable() && tp.p_is_variable() && tp.term_s.value == tp.term_p.value) rep = true;
            if (tp.p_is_variable() && tp.o_is_variable() && tp.term_p.value == tp.term_o.value) rep = true;
        }
        with_rep += rep;
    }
    std::cout << "  random queries: " << kept << " (" << with_rep << " with a repeated variable, "
              << nonempty << " with solutions)" << std::endl;
    return cases;
}

//---------------------------------------------------------------------------------------------------------------
// Runs on the id API
//---------------------------------------------------------------------------------------------------------------

struct counters {
    uint64_t runs = 0, bad = 0, nonempty_ok = 0;
};

static std::string vname(int veo, int trait, int join) {
    return std::string(veo ? "veo_simple" : "veo_adaptive") + "/" + (trait ? "trait_distinct" : "trait_size") +
           "/" + (join ? "join_v2" : "join");
}

template<class Algo>
static void run_join(Algo &algo, int join, id_sink &res, uint64_t limit) {
    if (join) algo.join_v2(res, limit, 600); else algo.join(res, limit, 600);
}

template<class Index, class Iterator, class Veo>
static void run_config(const std::string &name, Index &index, const std::vector<qcase> &cases, int veo, int trait,
                       counters &cnt) {
    typedef ltj::ltj_algorithm<Iterator, Veo> algorithm_type;
    for (size_t qi = 0; qi < cases.size(); ++qi) {
        const qcase &c = cases[qi];
        for (int join = 0; join < 2; ++join) {
            id_sink res(&c);
            {
                algorithm_type algo(&c.q, &index);
                run_join(algo, join, res, 0);
            }
            ++cnt.runs;
            std::sort(res.rows.begin(), res.rows.end());
            if (res.malformed || res.rows != c.expected) {
                if (++cnt.bad <= 5)
                    std::cout << "  " << name << " " << vname(veo, trait, join) << " '" << c.name << "': got "
                              << res.rows.size() << " expected " << c.expected.size()
                              << (res.malformed ? " (malformed tuples)" : "") << std::endl;
            } else if (!c.expected.empty()) {
                ++cnt.nonempty_ok;
            }
            //Limits: 1, 5 and exact. All and only valid solutions, no duplicates
            if (c.expected.empty() || (qi % 3 != 0 && qi >= 30)) continue;
            const uint64_t limits[3] = {1, 5, (uint64_t) c.expected.size()};
            for (uint64_t lim : limits) {
                id_sink lres(&c);
                algorithm_type algo(&c.q, &index);
                run_join(algo, join, lres, lim);
                ++cnt.runs;
                const uint64_t want = std::min<uint64_t>(lim, c.expected.size());
                bool ok = !lres.malformed && lres.rows.size() == want;
                std::sort(lres.rows.begin(), lres.rows.end());
                for (size_t k = 0; ok && k < lres.rows.size(); ++k) {
                    ok = std::binary_search(c.expected.begin(), c.expected.end(), lres.rows[k]);
                    if (k && lres.rows[k] == lres.rows[k - 1]) ok = false;
                }
                if (!ok) {
                    if (++cnt.bad <= 5)
                        std::cout << "  " << name << " " << vname(veo, trait, join) << " '" << c.name
                                  << "' limit " << lim << ": got " << lres.rows.size() << " expected " << want
                                  << std::endl;
                }
            }
        }
    }
}

template<class Index, class Iterator>
static void run_all(const std::string &name, Index &index, const std::vector<qcase> &cases) {
    counters cnt;
    using ltj::util::trait_size;
    using ltj::util::trait_distinct;
    run_config<Index, Iterator, ltj::veo::veo_adaptive<Iterator, trait_size>>(name, index, cases, 0, 0, cnt);
    run_config<Index, Iterator, ltj::veo::veo_adaptive<Iterator, trait_distinct>>(name, index, cases, 0, 1, cnt);
    run_config<Index, Iterator, ltj::veo::veo_simple<Iterator, trait_size>>(name, index, cases, 1, 0, cnt);
    run_config<Index, Iterator, ltj::veo::veo_simple<Iterator, trait_distinct>>(name, index, cases, 1, 1, cnt);
    check(cnt.bad == 0 && cnt.nonempty_ok > 0,
          name + ": " + std::to_string(cases.size()) + " queries, " + std::to_string(cnt.runs) + " runs, " +
          std::to_string(cnt.bad) + " wrong, " + std::to_string(cnt.nonempty_ok) + " non-empty correct");
}

template<class Index, class Iterator>
static void run_static(const std::string &name, const std::string &dname, const data_type &D,
                       const std::vector<qcase> &cases) {
    data_type D0 = D; //the constructor sorts it
    Index index(D0);
    run_all<Index, Iterator>(name + " / " + dname, index, cases);
}

static void apply_updates(data_type &cur, std::set<cltj::spo_triple> &S, const std::vector<cltj::spo_triple> &ins,
                          const std::vector<cltj::spo_triple> &rem, bool do_insert, bool do_remove, data_type &out,
                          std::function<void(const cltj::spo_triple &, bool)> f) {
    if (do_insert) for (const auto &t : ins) if (S.insert(t).second) f(t, true);
    if (do_remove) for (const auto &t : rem) if (S.erase(t)) f(t, false);
    out = data_type(S.begin(), S.end());
    (void) cur;
}

template<class Index, class Iterator>
static void run_dynamic(const std::string &name, const data_type &D, std::mt19937 &gen) {
    //Bulk with ~60% of the data, then insert loops (and s=p, p=o triples), then remove some of them
    data_type shuffled = D;
    std::shuffle(shuffled.begin(), shuffled.end(), gen);
    data_type bulk(shuffled.begin(), shuffled.begin() + std::max<size_t>(2, shuffled.size() * 6 / 10));
    std::set<cltj::spo_triple> S(bulk.begin(), bulk.end());
    data_type b0 = bulk;
    Index index(b0);
    std::vector<cltj::spo_triple> ins, rem;
    for (uint32_t p = 1; p <= N_PRED; ++p) {
        for (uint32_t e = 1; e <= N_ENT; e += (e % 3 == 0) ? 1 : 2) ins.push_back({{e, p, e}});
        ins.push_back({{p, p, p}});
        ins.push_back({{p, p, 5}});
        ins.push_back({{5, p, p}});
    }
    for (const auto &t : ins) if (t[0] == t[2] && t[1] % 2 == 1) rem.push_back(t); //loops with odd predicates
    size_t k = 0;
    for (const auto &t : S) if (k++ % 3 == 0) rem.push_back(t);
    data_type cur;
    std::function<void(const cltj::spo_triple &, bool)> f = [&index](const cltj::spo_triple &t, bool is_ins) {
        if (is_ins) index.insert(t); else index.remove(t);
    };
    std::mt19937 qgen(SEED + 7);
    apply_updates(cur, S, ins, rem, false, false, cur, f);
    auto cases = make_cases(qgen, cur, 40);
    run_all<Index, Iterator>(name + " bulk", index, cases);
    apply_updates(cur, S, ins, rem, true, false, cur, f);
    cases = make_cases(qgen, cur, 40);
    run_all<Index, Iterator>(name + " after inserting loops", index, cases);
    apply_updates(cur, S, ins, rem, false, true, cur, f);
    cases = make_cases(qgen, cur, 40);
    run_all<Index, Iterator>(name + " after removing loops", index, cases);
}

//---------------------------------------------------------------------------------------------------------------
// Copy, move and swap of the algorithm with the original still alive
//---------------------------------------------------------------------------------------------------------------

template<class Index, class Iterator, class Veo>
static void run_copies(const std::string &name, const data_type &D, const std::vector<qcase> &cases,
                       bool skip_move = false) {
    //skip_move: the move of veo_adaptive keeps pointing to the moved-from map of iterators (also without repetitions)
    typedef ltj::ltj_algorithm<Iterator, Veo> algorithm_type;
    data_type D0 = D;
    Index index(D0);
    uint64_t bad = 0, runs = 0, nonempty = 0;
    for (const qcase &c : cases) {
        for (int mode = 0; mode < 4; ++mode) {
            if (mode == 2 && skip_move) continue;
            id_sink res(&c);
            algorithm_type orig(&c.q, &index);
            if (mode == 0) { //copy constructor
                algorithm_type cp(orig);
                cp.join(res, 0, 600);
            } else if (mode == 1) { //copy assignment
                algorithm_type cp;
                cp = orig;
                cp.join_v2(res, 0, 600);
            } else if (mode == 2) { //move constructor (the original is not used afterwards)
                algorithm_type mv(std::move(orig));
                mv.join(res, 0, 600);
            } else { //swap
                algorithm_type other(&c.q, &index);
                other.swap(orig);
                orig.join_v2(res, 0, 600);
            }
            ++runs;
            std::sort(res.rows.begin(), res.rows.end());
            nonempty += !c.expected.empty();
            if (res.malformed || res.rows != c.expected) {
                if (++bad <= 5)
                    std::cout << "  " << name << " mode " << mode << " '" << c.name << "': got " << res.rows.size()
                              << " expected " << c.expected.size() << std::endl;
            }
        }
    }
    check(bad == 0 && nonempty > 0, name + ": copy/move/swap == direct result (" + std::to_string(runs) + " runs)");
}

//---------------------------------------------------------------------------------------------------------------
// Timeout when all the candidates are rejected
//---------------------------------------------------------------------------------------------------------------

static void run_timeout() {
    typedef cltj::compact_ltj index_type;
    typedef ltj::ltj_iterator_lite<index_type, uint8_t, uint64_t> iterator_type;
    typedef ltj::ltj_algorithm<iterator_type, ltj::veo::veo_adaptive<iterator_type, ltj::util::trait_size>> algo_type;
    //(i, 1, i+1): many subjects and no loop, so ?x ?p ?x rejects every candidate. The patterns (?y 2 ?z . ?y 2 ?w) bind ?y to k values
    //and ?y goes first (it is the only variable that is not lonely), so the rejecting scan of ?x is repeated k times: n*k rejections in total.
    //The timeout has a resolution of seconds, so the full scan must take clearly longer than it.
#ifdef __SANITIZE_ADDRESS__
    const uint32_t n = 100000, k = 10;
#else
    const uint32_t n = 100000, k = 400;
#endif
    data_type D;
    for (uint32_t i = 1; i <= n; ++i) D.push_back({{i, 1, i + 1}});
    for (uint32_t i = 1; i <= k; ++i) D.push_back({{i, 2, i + 1}});
    index_type index(D);
    query_type q = ::util::rdf::ids::get_query("?y 2 ?z . ?y 2 ?w . ?x ?p ?x");
    qcase c;
    c.nv = 5;
    c.col.fill(-1);
    c.col[0] = 0; c.col[1] = 1; c.col[2] = 2; c.col[3] = 3; c.col[4] = 4;
    typedef std::chrono::steady_clock clk;
    id_sink full(&c), cut(&c);
    auto t0 = clk::now();
    {
        algo_type algo(&q, &index);
        algo.join(full, 0, 0);
    }
    auto t1 = clk::now();
    {
        algo_type algo(&q, &index);
        algo.join(cut, 0, 1);
    }
    auto t2 = clk::now();
    const double full_s = std::chrono::duration<double>(t1 - t0).count();
    const double cut_s = std::chrono::duration<double>(t2 - t1).count();
    std::cout << "  rejecting " << n << " subjects: no timeout " << full_s << " s, timeout 1 s " << cut_s << " s"
              << std::endl;
    const bool distinguishable = full_s > 3.5; //More than the 2 s at which a 1 s timeout is noticed, with margin
    check(full.size() == 0 && cut.size() == 0, "a query that rejects all the candidates has no solutions");
#ifdef __SANITIZE_ADDRESS__
    (void) distinguishable; //Too slow to size the case under a sanitizer: only checked that it ends
#else
    check(!distinguishable || cut_s < full_s * 0.7,
          std::string("timeout stops a query that rejects all the candidates") +
          (distinguishable ? "" : " (full scan too fast to tell on this machine: only checked that it ends)"));
#endif
}

//---------------------------------------------------------------------------------------------------------------
// RDF
//---------------------------------------------------------------------------------------------------------------

static std::string sname(uint32_t i) { return "s" + std::to_string(i); }
static std::string pname(uint32_t i) { return "p" + std::to_string(i); }

static const char *RDF_OK[] = {
    "?x ?p ?x", "?x p1 ?x", "?x ?p ?x . ?x ?q ?y", "?x ?p ?y . ?y ?q ?y", "?x p2 ?x . ?x p1 ?y",
    "?x ?p ?x . ?y ?p ?y", "s3 ?p ?x . ?x ?q ?x", "?x p9 ?x"
};
static const char *RDF_BAD[] = {"?x ?x ?y", "?y ?x ?x", "?x ?x ?x", "s1 ?x ?x", "?x ?x s1", "?x ?p ?y . ?z ?z ?y"};

//Query -> cases with the patterns parsed as the RDF API does (constants must exist in the dictionaries)
template<class Dict>
static bool rdf_case(const std::string &qs, const data_type &D, Dict &dso, Dict &dp, qcase &c,
                     std::vector<bool> &in_p, std::string &err) {
    ::util::rdf::ht_var_id_type ht;
    in_p.clear();
    query_type q;
    try {
        for (cltj::user_triple &tok : ::util::rdf::str::get_query(qs)) {
            auto p = ::util::rdf::str::get_triple_pattern(tok, ht, in_p, dso, dp);
            if (!p.first) return false;
            q.push_back(p.second);
        }
    } catch (const std::invalid_argument &e) {
        err = e.what();
        return false;
    }
    return make_case(qs, q, D, c, 1ULL << 40);
}

static void run_rdf(const data_type &D) {
    typedef cltj::compact_ltj index_type;
    typedef ltj::ltj_iterator_lite<index_type, uint8_t, uint64_t> iterator_type;
    typedef ltj::ltj_algorithm<iterator_type, ltj::veo::veo_adaptive<iterator_type, ltj::util::trait_size>> algo_type;

    std::map<std::string, uint64_t> map_so, map_p;
    for (uint32_t i = 1; i <= N_ENT; ++i) map_so[sname(i)] = i;
    for (uint32_t i = 1; i <= N_PRED; ++i) map_p[pname(i)] = i;
    dict::basic_map dso(map_so), dp(map_p);
    data_type D0 = D;
    index_type index(D0);

    //1. Static index + join_str
    uint64_t bad = 0, nonempty = 0;
    for (const char *qs : RDF_OK) {
        qcase c;
        std::vector<bool> in_p;
        std::string err;
        const bool found = rdf_case(qs, D, dso, dp, c, in_p, err);
        if (!found) { //only "?x p9 ?x" (p9 does not exist)
            if (std::string(qs) != "?x p9 ?x") { ++bad; std::cout << "  not parsed: " << qs << std::endl; }
            continue;
        }
        query_type q = c.q;
        str_sink res(&c);
        algo_type algo(&q, &index);
        algo.join_str(res, in_p, dso, dp, 0, 600);
        dso.reset_cache();
        dp.reset_cache();
        std::sort(res.rows.begin(), res.rows.end());
        nonempty += !c.expected.empty();
        if (res.malformed || res.rows != c.expected) {
            ++bad;
            std::cout << "  join_str '" << qs << "': got " << res.rows.size() << " expected " << c.expected.size()
                      << std::endl;
        }
    }
    check(bad == 0 && nonempty > 0, "rdf join_str (static index + basic_map) == naive (" +
                                   std::to_string(nonempty) + " non-empty queries)");

    //2. Variable repeated with the predicate: clear error, no solutions
    bad = 0;
    for (const char *qs : RDF_BAD) {
        qcase c;
        std::vector<bool> in_p;
        std::string err;
        rdf_case(qs, D, dso, dp, c, in_p, err);
        if (err.empty() || err.find("?") == std::string::npos) {
            ++bad;
            std::cout << "  no error for '" << qs << "'" << std::endl;
        }
    }
    check(bad == 0, "rdf: a variable repeated with the predicate throws invalid_argument naming it");

    //3. cltj_rdf_dyn::query
    cltj::cltj_rdf_dyn dyn;
    for (const auto &t : D) dyn.insert(sname(t[0]) + " " + pname(t[1]) + " " + sname(t[2]));
    bad = 0;
    nonempty = 0;
    for (const char *qs : RDF_OK) {
        qcase c;
        std::vector<bool> in_p;
        std::string err;
        const bool found = rdf_case(qs, D, dso, dp, c, in_p, err);
        if (!found) c.nv = 0;
        str_sink res(&c);
        const bool r = dyn.query(qs, res, 0, 600);
        if (!found) { //constant not in the dictionary: false, nothing added
            if (r || res.size() != 0) { ++bad; std::cout << "  dyn '" << qs << "' should fail" << std::endl; }
            continue;
        }
        std::sort(res.rows.begin(), res.rows.end());
        nonempty += !c.expected.empty();
        if (!r || res.malformed || res.rows != c.expected) {
            ++bad;
            std::cout << "  dyn '" << qs << "': got " << res.rows.size() << " expected " << c.expected.size()
                      << " ret=" << r << std::endl;
        }
    }
    check(bad == 0 && nonempty > 0, "rdf cltj_rdf_dyn::query == naive (" + std::to_string(nonempty) +
                                   " non-empty queries)");

    //4. Errors through query(): false, empty result, and the next valid query still works
    bad = 0;
    qcase cok;
    std::vector<bool> in_p;
    std::string err;
    rdf_case("?x ?p ?x", D, dso, dp, cok, in_p, err);
    std::streambuf *old = std::cerr.rdbuf();
    std::ostringstream captured;
    std::cerr.rdbuf(captured.rdbuf());
    for (const char *qs : RDF_BAD) {
        qcase c;
        c.nv = 0;
        c.col.fill(-1);
        str_sink res(&c);
        if (dyn.query(qs, res, 0, 600) || res.size() != 0) { ++bad; std::cout << "  '" << qs << "' not rejected\n"; }
        str_sink res2(&cok);
        const bool r2 = dyn.query("?x ?p ?x", res2, 0, 600);
        std::sort(res2.rows.begin(), res2.rows.end());
        if (!r2 || res2.malformed || res2.rows != cok.expected) {
            ++bad;
            std::cout << "  valid query after '" << qs << "' fails: got " << res2.rows.size() << " expected "
                      << cok.expected.size() << std::endl;
        }
    }
    std::cerr.rdbuf(old);
    check(bad == 0 && captured.str().find("variable") != std::string::npos,
          "rdf cltj_rdf_dyn::query rejects the predicate repetition (message on cerr) and keeps working");
}

//---------------------------------------------------------------------------------------------------------------

int main() {
    std::cout << "seed = " << SEED << std::endl;
    std::mt19937 gen(SEED);
    typedef cltj::compact_ltj lite_index;
    typedef cltj::uncompact_ltj unc_index;
    typedef cltj::compact_ltj_metatrie meta_index;
    typedef cltj::compact_dyn_ltj dyn_index;
    typedef cltj::compact_ltj_metatrie_dyn metadyn_index;

    struct dataset { std::string name; data_type D; };
    std::vector<dataset> sets;
    sets.push_back({"dense", gen_random(gen, 300, false)});
    sets.push_back({"sparse", gen_random(gen, 25, false)});
    sets.push_back({"no loops", gen_random(gen, 120, true)});
    sets.push_back({"all loops", gen_all_loops(gen)});
    sets.push_back({"n=2", data_type{{{1, 1, 1}}, {{1, 2, 2}}}});

    for (const auto &ds : sets) {
        std::cout << "dataset " << ds.name << " (" << ds.D.size() << " triples)" << std::endl;
        std::mt19937 qgen(SEED + 1);
        std::vector<qcase> cases = make_cases(qgen, ds.D, 200);
        run_static<lite_index, ltj::ltj_iterator_lite<lite_index, uint8_t, uint64_t>>("compact_ltj", ds.name, ds.D, cases);
        run_static<unc_index, ltj::ltj_iterator_lite<unc_index, uint8_t, uint64_t>>("uncompact_ltj", ds.name, ds.D, cases);
        run_static<meta_index, ltj::ltj_iterator_metatrie<meta_index, uint8_t, uint64_t>>("compact_ltj_metatrie", ds.name, ds.D, cases);
        run_static<dyn_index, ltj::ltj_iterator_dyn<dyn_index, uint8_t, uint64_t>>("compact_dyn_ltj", ds.name, ds.D, cases);
        run_static<metadyn_index, ltj::ltj_iterator_metatrie_dyn<metadyn_index, uint8_t, uint64_t>>("compact_ltj_metatrie_dyn", ds.name, ds.D, cases);
    }

    std::cout << "dynamic updates" << std::endl;
    run_dynamic<dyn_index, ltj::ltj_iterator_dyn<dyn_index, uint8_t, uint64_t>>("compact_dyn_ltj", sets[0].D, gen);
    run_dynamic<metadyn_index, ltj::ltj_iterator_metatrie_dyn<metadyn_index, uint8_t, uint64_t>>("compact_ltj_metatrie_dyn", sets[0].D, gen);

    std::cout << "copies" << std::endl;
    {
        std::mt19937 qgen(SEED + 1);
        std::vector<qcase> cases = make_cases(qgen, sets[0].D, 0);
        typedef ltj::ltj_iterator_lite<lite_index, uint8_t, uint64_t> it_type;
        run_copies<lite_index, it_type, ltj::veo::veo_simple<it_type, ltj::util::trait_size>>("compact_ltj veo_simple", sets[0].D, cases);
        run_copies<lite_index, it_type, ltj::veo::veo_adaptive<it_type, ltj::util::trait_size>>("compact_ltj veo_adaptive", sets[0].D, cases, true);
    }

    std::cout << "timeout" << std::endl;
    run_timeout();

    std::cout << "rdf" << std::endl;
    run_rdf(sets[0].D);

    std::cout << n_ok << " checks OK, " << n_fail << " FAIL" << std::endl;
    return n_fail == 0 ? 0 : 1;
}
