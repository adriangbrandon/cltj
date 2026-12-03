/*
 * test-veo-adaptive.cpp
 *
 * Tests for veo_adaptive:
 *  1. Ties: with equal weights the variable chosen is the one that appears first in the query, and the
 *     sequence of variables is the same in every descent (after done() and going down again).
 *  2. Without ties the variable with the smallest weight is chosen, even if it appears later.
 *  3. Counts of ltj_algorithm with veo_adaptive (limit = 0, trait_size and trait_distinct) against a
 *     naive evaluator, for the four index families.
 * The VEO is exercised directly (tests 1 and 2) with a mock iterator whose weights are given by the
 * test. Self-contained: datasets are generated in memory with a fixed seed. Returns != 0 if any check fails.
 * Preconditions: no variable is repeated within a triple pattern; static predicates are 1..P contiguous.
 */

#include <iostream>
#include <random>
#include <set>
#include <map>
#include <string>
#include <api/cltj_ids.hpp>

using namespace std;

static const uint32_t SEED = 42;
static uint64_t n_ok = 0, n_fail = 0;

static void check(bool cond, const std::string &what) {
    if (cond) {
        ++n_ok;
        std::cout << "OK   " << what << std::endl;
    } else {
        ++n_fail;
        std::cout << "FAIL " << what << std::endl;
    }
}

typedef std::vector<cltj::spo_triple> data_type;
typedef std::vector<ltj::triple_pattern> query_type;

//---------------------------------------------------------------------------------------------------
// Tests 1 and 2: the VEO alone
//---------------------------------------------------------------------------------------------------

//Iterator with the weights of its three components fixed by the test
struct mock_iterator {
    typedef uint8_t var_type;
    typedef int index_scheme_type;
    const ltj::triple_pattern *tp = nullptr;
    uint64_t ws = 0, wp = 0, wo = 0;
    bool is_variable_subject(var_type v) const { return tp->s_is_variable() && tp->term_s.value == v; }
    bool is_variable_predicate(var_type v) const { return tp->p_is_variable() && tp->term_p.value == v; }
    bool is_variable_object(var_type v) const { return tp->o_is_variable() && tp->term_o.value == v; }
};

struct mock_trait {
    static uint64_t subject(const mock_iterator &it) { return it.ws; }
    static uint64_t predicate(const mock_iterator &it) { return it.wp; }
    static uint64_t object(const mock_iterator &it) { return it.wo; }
};

typedef ltj::veo::veo_adaptive<mock_iterator, mock_trait> mock_veo;

//Variables of the query in order of first appearance (s, p, o of each pattern), split in those that appear
//in more than one pattern (handled by the VEO) and lonely ones. No variable is repeated within a pattern.
static void classify(const query_type &q, std::vector<uint8_t> &multi, std::vector<uint8_t> &lonely) {
    std::vector<uint8_t> order;
    std::map<uint8_t, int> count;
    for (const auto &tp : q) {
        if (tp.s_is_variable()) { uint8_t v = tp.term_s.value; if (!count[v]++) order.push_back(v); }
        if (tp.p_is_variable()) { uint8_t v = tp.term_p.value; if (!count[v]++) order.push_back(v); }
        if (tp.o_is_variable()) { uint8_t v = tp.term_o.value; if (!count[v]++) order.push_back(v); }
    }
    for (uint8_t v : order) (count[v] > 1 ? multi : lonely).push_back(v);
}

//Backtracking skeleton of ltj_algorithm::join with 2 "values" per variable; records the variables chosen
//in each complete descent
static void descend(mock_veo &veo, uint64_t j, std::vector<uint8_t> &path,
                    std::vector<std::vector<uint8_t>> &paths) {
    if (j == veo.size()) {
        paths.push_back(path);
        return;
    }
    uint8_t x = veo.next();
    path.push_back(x);
    for (int val = 0; val < 2; ++val) {
        veo.down();
        descend(veo, j + 1, path, paths);
        veo.up();
    }
    path.pop_back();
    veo.done();
}

//weight_of(var) gives the weight of the variable in all its patterns; expected is the exact order
//of the variables, which every descent must follow
static void run_veo(const std::string &what, const std::string &qs,
                    const std::map<uint8_t, uint64_t> &weight_of, bool by_weight) {
    query_type q = ::util::rdf::ids::get_query(qs);
    std::vector<uint8_t> multi, lonely;
    classify(q, multi, lonely);
    std::vector<mock_iterator> iters(q.size());
    ltj::veo::veo_adaptive<mock_iterator, mock_trait>::var_to_iterators_type var_iters;
    for (size_t i = 0; i < q.size(); ++i) {
        iters[i].tp = &q[i];
        auto w = [&](uint8_t v) { auto it = weight_of.find(v); return it == weight_of.end() ? 0 : it->second; };
        if (q[i].s_is_variable()) { iters[i].ws = w(q[i].term_s.value); var_iters[q[i].term_s.value].push_back(&iters[i]); }
        if (q[i].p_is_variable()) { iters[i].wp = w(q[i].term_p.value); var_iters[q[i].term_p.value].push_back(&iters[i]); }
        if (q[i].o_is_variable()) { iters[i].wo = w(q[i].term_o.value); var_iters[q[i].term_o.value].push_back(&iters[i]); }
    }
    mock_veo veo(&q, &iters, &var_iters, nullptr);

    std::vector<uint8_t> expected = multi;
    if (by_weight) {
        std::stable_sort(expected.begin(), expected.end(), [&](uint8_t a, uint8_t b) {
            return weight_of.at(a) < weight_of.at(b);
        });
    }
    expected.insert(expected.end(), lonely.begin(), lonely.end());

    std::vector<std::vector<uint8_t>> paths;
    std::vector<uint8_t> path;
    descend(veo, 0, path, paths);
    uint64_t bad = 0;
    for (const auto &p : paths) if (p != expected) ++bad;
    const uint64_t n = q.size() ? expected.size() : 0;
    uint64_t exp_paths = 1;
    for (uint64_t i = 0; i < n; ++i) exp_paths *= 2;
    check(bad == 0 && paths.size() == exp_paths && veo.size() == expected.size(),
          what + ": " + qs + " (" + std::to_string(paths.size() - bad) + "/" + std::to_string(paths.size())
          + " descents follow the expected order)");
}

//Test 1: all weights equal
static void test_ties() {
    const char *queries[] = {
        "?a 1 ?b . ?b 2 ?c . ?c 3 ?d . ?d 4 ?a",      //4 variables, all tied
        "?a 1 ?b . ?b 2 ?c . ?c 3 ?d . ?d 4 ?e . ?e 5 ?a", //5 variables
        "?x 1 ?y . ?x 2 ?z . ?x 3 ?w . ?y 4 ?z",       //star with ties; w lonely
        "?x 1 ?y . ?z 2 ?y . ?w 3 ?y",                  //only y is not lonely (1 variable)
        "?x 1 ?y . ?y 2 ?z",                            //1 variable + lonely
        "?x 1 ?y",                                      //all lonely
        "?x ?p ?y . ?z ?p ?y",                          //predicate variable shared
        "?c ?b ?a . ?a ?b ?c"                           //all in the 'reverse' order of ids
    };
    for (const char *qs : queries) {
        std::map<uint8_t, uint64_t> w; //empty: every weight is 0 (tie)
        run_veo("test 1 (ties)", qs, w, false);
        //also with a non-zero constant weight
        query_type q = ::util::rdf::ids::get_query(qs);
        std::vector<uint8_t> multi, lonely;
        classify(q, multi, lonely);
        for (uint8_t v : multi) w[v] = 7;
        for (uint8_t v : lonely) w[v] = 7;
        run_veo("test 1 (ties, weight 7)", qs, w, false);
    }
    //Ties among a subset: the minimum is unique but the rest tie
    {
        const char *qs = "?a 1 ?b . ?b 2 ?c . ?c 3 ?d . ?d 4 ?a";
        query_type q = ::util::rdf::ids::get_query(qs);
        std::vector<uint8_t> multi, lonely;
        classify(q, multi, lonely);
        std::map<uint8_t, uint64_t> w;
        for (size_t i = 0; i < multi.size(); ++i) w[multi[i]] = 10;
        w[multi[3]] = 3; //last one first, then a, b, c in position order
        //run_veo with by_weight uses a stable sort, which is exactly "weight, then position"
        run_veo("test 1 (one smaller, rest tied)", qs, w, true);
    }
}

//Test 2: distinct weights; the order is by weight whatever the position
static void test_no_ties() {
    const char *queries[] = {
        "?a 1 ?b . ?b 2 ?c . ?c 3 ?d . ?d 4 ?a",
        "?x 1 ?y . ?x 2 ?z . ?x 3 ?w . ?y 4 ?z",
        "?x ?p ?y . ?z ?p ?y . ?z 1 ?x",
        "?x 1 ?y . ?x 2 ?z"                              //single non-lonely variable
    };
    std::mt19937 gen(SEED);
    for (const char *qs : queries) {
        query_type q = ::util::rdf::ids::get_query(qs);
        std::vector<uint8_t> multi, lonely;
        classify(q, multi, lonely);
        std::vector<uint64_t> ws;
        //Increasing, decreasing and random permutations of the weights
        for (int mode = 0; mode < 6; ++mode) {
            std::vector<uint64_t> perm;
            for (size_t i = 0; i < multi.size(); ++i) perm.push_back(10 + 5 * i);
            if (mode == 1) std::reverse(perm.begin(), perm.end());
            if (mode >= 2) std::shuffle(perm.begin(), perm.end(), gen);
            std::map<uint8_t, uint64_t> w;
            for (size_t i = 0; i < multi.size(); ++i) w[multi[i]] = perm[i];
            for (uint8_t v : lonely) w[v] = 1; //irrelevant for lonely variables
            run_veo("test 2 (no ties, mode " + std::to_string(mode) + ")", qs, w, true);
        }
    }
}

//---------------------------------------------------------------------------------------------------
// Test 3: counts against a naive evaluator
//---------------------------------------------------------------------------------------------------

static data_type to_data(const std::set<cltj::spo_triple> &S) {
    return data_type(S.begin(), S.end());
}

//Random dataset: predicates 1..n_preds (all present), entities 1..n_ent
static data_type gen_random(std::mt19937 &gen, uint32_t n_triples, uint32_t n_ent, uint32_t n_preds) {
    std::set<cltj::spo_triple> S;
    std::uniform_int_distribution<uint32_t> ent(1, n_ent), pred(1, n_preds);
    for (uint32_t p = 1; p <= n_preds; ++p) S.insert({{ent(gen), p, ent(gen)}});
    while (S.size() < n_triples) S.insert({{ent(gen), pred(gen), ent(gen)}});
    return to_data(S);
}

//Regular graph: many equal weights (every node has the same degree for every predicate)
static data_type gen_regular() {
    std::set<cltj::spo_triple> S;
    for (uint32_t i = 0; i < 8; ++i)
        for (uint32_t p = 1; p <= 4; ++p) {
            S.insert({{i + 1, p, (i + p) % 8 + 1}});
            S.insert({{i + 1, p, (i + 2 * p + 1) % 8 + 1}});
        }
    return to_data(S);
}

static data_type gen_two_triples() {
    std::set<cltj::spo_triple> S;
    S.insert({{1, 1, 2}});
    S.insert({{2, 4, 1}});
    S.insert({{3, 2, 3}});
    S.insert({{3, 3, 3}});
    return to_data(S);
}

//Naive evaluator (see test-timeout-period)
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
            if (!isv[k]) {
                ok = (t[k] == val[k]);
            } else if (bind[val[k]] == 0) {
                bind[val[k]] = t[k];
                assigned.push_back(val[k]);
            } else {
                ok = (bind[val[k]] == t[k]);
            }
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

struct group {
    uint64_t total = 0, bad = 0;
    void compare(uint64_t got, uint64_t expected, const std::string &ctx) {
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

static const char *QUERIES[] = {
    //paths
    "?x 1 ?y . ?y 2 ?z",
    "?x 1 ?y . ?y 2 ?z . ?z 3 ?w",
    //cycles
    "?x 1 ?y . ?y 2 ?z . ?z 3 ?x",
    "?x 1 ?y . ?y 1 ?z . ?z 1 ?w . ?w 1 ?x",
    //stars
    "?x 1 ?y . ?x 2 ?z . ?x 3 ?w",
    "?x 1 ?y . ?z 2 ?y . ?w 3 ?y",
    "?x 1 ?y . ?x 2 ?z . ?y 3 ?z . ?z 4 ?x",
    //constants
    "1 ?p ?o",
    "?s 2 2",
    "1 1 ?o",
    "?x 1 ?y . ?y 2 3",
    "2 ?p ?y . ?y ?q 3",
    //variable predicate
    "?x ?p ?y . ?y ?q ?z",
    "?x ?p ?y . ?z ?p ?y",
    "?x ?p ?y . ?y ?p ?z . ?z ?p ?x",
    //lonely variables and single variable
    "?x 1 ?y",
    "?x ?y ?z",
    "?x 1 ?y . ?x 2 ?z",
    //no results
    "?x 1 ?y . ?y 2 999",
    "?x 2 999",
    "?x 1 ?y . ?y 2 ?z . ?z 3 ?w . ?w 4 ?v . ?v 1 999"
};

template<class Index, class Iterator, class Veo>
static void test_counts(const std::string &name, const data_type &D) {
    typedef ltj::ltj_algorithm<Iterator, Veo> algorithm_type;
    typedef ::util::results_collector<typename algorithm_type::tuple_type> results_type;
    data_type D0 = D; //the index constructor reorders D
    Index index(D0);
    group g;
    uint64_t nonzero = 0, zero = 0;
    for (const char *qs : QUERIES) {
        query_type q = ::util::rdf::ids::get_query(qs);
        const uint64_t expected = naive_count(q, D);
        if (expected > 0) ++nonzero; else ++zero;
        for (int variant = 0; variant < 2; ++variant) {
            results_type res;
            algorithm_type ltj(&q, &index);
            if (variant == 0) ltj.join(res, 0, 600); else ltj.join_v2(res, 0, 600);
            g.compare(res.size(), expected, std::string(qs) + (variant == 0 ? " join" : " join_v2"));
        }
    }
    check(nonzero > 0 && zero > 0, name + ": test queries include empty and non-empty results");
    g.report(name + ": counts == naive");
}

template<class Index, class Iterator>
static void run_index(const std::string &name, const std::string &dname, const data_type &D) {
    typedef ltj::veo::veo_adaptive<Iterator, ltj::util::trait_size> va_size;
    typedef ltj::veo::veo_adaptive<Iterator, ltj::util::trait_distinct> va_distinct;
    test_counts<Index, Iterator, va_size>(name + "/" + dname + "/trait_size", D);
    test_counts<Index, Iterator, va_distinct>(name + "/" + dname + "/trait_distinct", D);
}

int main() {
    std::cout << "seed = " << SEED << std::endl;
    std::mt19937 gen(SEED);

    test_ties();
    test_no_ties();

    std::vector<std::pair<std::string, data_type>> datasets;
    datasets.push_back({"random500", gen_random(gen, 500, 30, 4)});
    datasets.push_back({"random-small", gen_random(gen, 40, 10, 4)});
    datasets.push_back({"regular", gen_regular()});
    datasets.push_back({"four-triples", gen_two_triples()});

    typedef cltj::compact_ltj lite_index;
    typedef cltj::compact_ltj_metatrie meta_index;
    typedef cltj::compact_dyn_ltj dyn_index;
    typedef cltj::compact_ltj_metatrie_dyn metadyn_index;
    typedef ltj::ltj_iterator_lite<lite_index, uint8_t, uint64_t> it_lite;
    typedef ltj::ltj_iterator_metatrie<meta_index, uint8_t, uint64_t> it_meta;
    typedef ltj::ltj_iterator_dyn<dyn_index, uint8_t, uint64_t> it_dyn;
    typedef ltj::ltj_iterator_metatrie_dyn<metadyn_index, uint8_t, uint64_t> it_metadyn;

    for (const auto &ds : datasets) {
        std::cout << "dataset " << ds.first << ": " << ds.second.size() << " triples" << std::endl;
        run_index<lite_index, it_lite>("compact_ltj", ds.first, ds.second);
        run_index<meta_index, it_meta>("compact_ltj_metatrie", ds.first, ds.second);
        run_index<dyn_index, it_dyn>("compact_dyn_ltj", ds.first, ds.second);
        run_index<metadyn_index, it_metadyn>("compact_ltj_metatrie_dyn", ds.first, ds.second);
    }

    std::cout << n_ok << " checks OK, " << n_fail << " FAIL" << std::endl;
    return n_fail == 0 ? 0 : 1;
}
