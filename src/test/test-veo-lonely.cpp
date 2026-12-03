/*
 * test-veo-lonely.cpp
 *
 * Tests for the order of the lonely variables in veo_adaptive: in a pattern (?s, p, ?o) where ?s and ?o
 * are lonely and p is a constant or not lonely, ?o is bound before ?s. Checks the order given by next()
 * and the number of results (limit=0) against a naive evaluator. Returns != 0 if any check fails.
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
    if (cond) ++n_ok; else ++n_fail;
    std::cout << (cond ? "OK   " : "FAIL ") << what << std::endl;
}

typedef std::vector<cltj::spo_triple> data_type;
typedef std::vector<ltj::triple_pattern> query_type;

static data_type gen_random(std::mt19937 &gen, uint32_t n_triples, uint32_t n_ent, uint32_t n_preds) {
    std::set<cltj::spo_triple> S;
    std::uniform_int_distribution<uint32_t> ent(1, n_ent), pred(1, n_preds);
    for (uint32_t p = 1; p <= n_preds; ++p) S.insert({{ent(gen), p, ent(gen)}});
    while (S.size() < n_triples) S.insert({{ent(gen), pred(gen), ent(gen)}});
    return data_type(S.begin(), S.end());
}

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

//Order of the variables given by next(); expected is a string of variable names (e.g. "b a")
template<class Index, class Iterator, class Veo>
static void check_order(Index &index, const std::string &qs, const std::string &expected) {
    typedef std::unordered_map<uint8_t, std::vector<Iterator *>> var_map;
    query_type q = ::util::rdf::ids::get_query(qs);
    std::vector<Iterator> its;
    its.reserve(q.size());
    var_map vm;
    std::map<char, uint8_t> id; //name -> id
    for (size_t i = 0; i < q.size(); ++i) {
        its.emplace_back(Iterator(&q[i], &index));
        const ltj::triple_pattern &t = q[i];
        if (t.s_is_variable()) vm[t.term_s.value].push_back(&its[i]);
        if (t.p_is_variable()) vm[t.term_p.value].push_back(&its[i]);
        if (t.o_is_variable()) vm[t.term_o.value].push_back(&its[i]);
    }
    //names: the tokens of the query are "s p o" separated by "." between patterns (4 tokens per pattern)
    {
        std::vector<std::string> tok;
        std::string cur;
        for (char c : qs + " ") {
            if (c == ' ') { if (!cur.empty()) tok.push_back(cur); cur.clear(); } else cur += c;
        }
        for (size_t i = 0; i < q.size(); ++i) {
            const ltj::triple_pattern &t = q[i];
            if (t.s_is_variable()) id[tok[4 * i][1]] = t.term_s.value;
            if (t.p_is_variable()) id[tok[4 * i + 1][1]] = t.term_p.value;
            if (t.o_is_variable()) id[tok[4 * i + 2][1]] = t.term_o.value;
        }
    }
    Veo veo(&q, &its, &vm, &index);
    std::string got;
    for (size_t i = 0, n = veo.size(); i < n; ++i) {
        uint8_t v = veo.next();
        for (auto &kv : id) if (kv.second == v) got += kv.first;
    }
    std::string e;
    for (char c : expected) if (c != ' ') e += c;
    check(got == e, "order of '" + qs + "': got " + got + " expected " + e);
}

static const char *QUERIES[] = {
    "?a 1 ?b", "?a ?p ?b . ?c ?p ?d", "?a ?p ?b", "?a 1 ?b . ?b 2 ?c", "?a 1 5 . ?b 1 ?c",
    "?a 1 ?b . ?c 2 ?d", "?a 1 ?b . ?c 2 ?b", "?a ?p ?b . ?b ?q ?c", "?a 1 ?b . ?b 1 ?c . ?c 1 ?d",
    "?a 1 ?b . ?a 2 ?c", "?a ?p 3", "7 ?p ?b", "?a 1 ?b . ?c ?p ?d . ?e ?p 2"
};

template<class Index, class Iterator>
static void run(const std::string &name, const data_type &D) {
    typedef ltj::veo::veo_adaptive<Iterator, ltj::util::trait_size> veo_type;
    typedef ltj::ltj_algorithm<Iterator, veo_type> algorithm_type;
    typedef ::util::results_collector<typename algorithm_type::tuple_type> results_type;
    data_type D0 = D;
    Index index(D0);
    check_order<Index, Iterator, veo_type>(index, "?a 1 ?b", "b a");
    check_order<Index, Iterator, veo_type>(index, "?a ?p ?b . ?c ?p ?d", "p b a d c");
    check_order<Index, Iterator, veo_type>(index, "?a ?p ?b", "a p b");
    check_order<Index, Iterator, veo_type>(index, "?a 1 ?b . ?b 2 ?c", "b a c");
    check_order<Index, Iterator, veo_type>(index, "?a 1 5 . ?b 1 ?c", "a c b");
    check_order<Index, Iterator, veo_type>(index, "?a 1 ?b . ?c 2 ?d", "b a d c");
    uint64_t bad = 0, nonzero = 0;
    for (const char *qs : QUERIES) {
        query_type q = ::util::rdf::ids::get_query(qs);
        const uint64_t expected = naive_count(q, D);
        nonzero += expected > 0;
        results_type res;
        algorithm_type ltj(&q, &index);
        ltj.join(res, 0, 600);
        if (res.size() != expected) {
            ++bad;
            std::cout << "  " << qs << ": got " << res.size() << " expected " << expected << std::endl;
        }
    }
    check(bad == 0 && nonzero > 0, name + ": counts == naive (" + std::to_string(nonzero) + " non-empty queries)");
}

int main() {
    std::cout << "seed = " << SEED << std::endl;
    std::mt19937 gen(SEED);
    const data_type D = gen_random(gen, 150, 12, 3);
    typedef cltj::compact_ltj lite_index;
    typedef cltj::compact_ltj_metatrie meta_index;
    run<lite_index, ltj::ltj_iterator_lite<lite_index, uint8_t, uint64_t>>("compact_ltj", D);
    run<meta_index, ltj::ltj_iterator_metatrie<meta_index, uint8_t, uint64_t>>("compact_ltj_metatrie", D);
    std::cout << n_ok << " checks OK, " << n_fail << " FAIL" << std::endl;
    return n_fail == 0 ? 0 : 1;
}
