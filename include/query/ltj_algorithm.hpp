/*
 * ltj_algorithm.hpp
 * Copyright (C) 2020 Author removed for double-blind evaluation
 *
 *
 * This is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This software is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */



#ifndef RING_LTJ_ALGORITHM_HPP
#define RING_LTJ_ALGORITHM_HPP


#include <array>
#include <memory>
#include <triple_pattern.hpp>
//#include <ltj_iterator.hpp>
#include <dict/dict_map.hpp>
#include <query/ltj_iterator_basic.hpp>
#include <query/ltj_iterator_lite.hpp>
#include <query/ltj_iterator_dyn.hpp>
#include <query/ltj_iterator_metatrie.hpp>
#include <query/ltj_iterator_metatrie_dyn.hpp>
#include <veo/veo_simple.hpp>
#include <veo/veo_adaptive.hpp>
#include <results/results.hpp>
#include <util/rdf_util.hpp>

#define EXPT_TIME_SOL 0

namespace ltj {

    template<class iterator_t = ltj_iterator_lite<cltj::compact_ltj, uint8_t, uint64_t>,
             class veo_t = veo::veo_adaptive<iterator_t, util::trait_size> >
    class ltj_algorithm {

    public:
        typedef uint64_t value_type;
        typedef uint64_t size_type;
        typedef iterator_t ltj_iter_type;
        typedef typename ltj_iter_type::var_type var_type;
        typedef typename ltj_iter_type::index_scheme_type index_scheme_type;
        typedef typename ltj_iter_type::value_type const_type;
        typedef veo_t veo_type;
        typedef unordered_map<var_type, vector<ltj_iter_type*>> var_to_iterators_type;
        //! Repeated occurrences of a variable inside a pattern: (pointer to the iterator, internal variable)
        typedef unordered_map<var_type, vector<pair<ltj_iter_type*, var_type>>> repeated_type;
        typedef vector<pair<var_type, const_type>> tuple_type;
        typedef vector<std::string> tuple_str_type;
        typedef chrono::high_resolution_clock::time_point time_point_type;
        //! Number of calls to search between two clock readings for the timeout (power of 2)
        static const size_type timeout_check_period = 4096;
        static_assert((timeout_check_period & (timeout_check_period - 1)) == 0,
                      "timeout_check_period must be a power of 2");
        //typedef ::util::results_collector<tuple_type> results_type;

    private:
        const vector<triple_pattern>* m_ptr_triple_patterns;
        veo_type m_veo;
        index_scheme_type* m_ptr_ring;
        vector<ltj_iter_type> m_iterators;
        var_to_iterators_type m_var_to_iterators;
        bool m_is_empty = false;
        //! Only for queries with a variable repeated inside a pattern (null otherwise, the usual case): all the state
        //! is behind this single pointer. In the patterns of the iterators the 2nd and 3rd occurrences are replaced by
        //! internal variables, which are checked when the variable is bound. In those of the VEO they are marked as
        //! constants, so it does not see them. It is immutable once built, so copies can share it.
        struct repeated_state {
            vector<triple_pattern> iter_patterns;
            vector<triple_pattern> veo_patterns;
            vector<array<uint64_t, 3>> list; //(index of the iterator, variable, internal variable): only to build reps, then freed
            repeated_type reps;
        };
        std::shared_ptr<repeated_state> m_rep;
        //! Calls to search*, only used to decide when to read the clock for the timeout.
        //! It is deliberately not reset in join* nor copied in copy/move/swap: it only sets the phase of the readings.
        size_type m_search_calls = 0;

        //! Reads the clock only once every timeout_check_period calls to search*.
        //! Returns true if the timeout has expired.
        inline bool timeout_expired(const time_point_type start, const size_type timeout_seconds){
            if(timeout_seconds == 0 || (m_search_calls++ & (timeout_check_period - 1)) != 0) return false;
            time_point_type stop = chrono::high_resolution_clock::now();
            auto sec = chrono::duration_cast<chrono::seconds>(stop-start).count();
            return (size_type) sec > timeout_seconds; //sec is never negative
        }


        void copy(const ltj_algorithm &o) {
            m_ptr_triple_patterns = o.m_ptr_triple_patterns;
            m_veo = o.m_veo;
            m_ptr_ring = o.m_ptr_ring;
            m_iterators = o.m_iterators;
            m_var_to_iterators = o.m_var_to_iterators;
            m_is_empty = o.m_is_empty;
            m_rep = o.m_rep;
        }


        //! True if some variable is repeated inside a pattern. Allocates nothing.
        bool has_repeated() const {
            for(const auto &triple : *m_ptr_triple_patterns){
                const term_pattern* t[3] = {&triple.term_s, &triple.term_p, &triple.term_o};
                for(size_type k = 1; k < 3; ++k){
                    for(size_type l = 0; l < k; ++l){
                        if(t[k]->is_variable && t[l]->is_variable && t[k]->value == t[l]->value) return true;
                    }
                }
            }
            return false;
        }

        //! Creates the state of a query with a variable repeated inside a pattern: the patterns of the iterators and
        //! of the VEO, and the list of (index of the iterator, variable, internal variable) of each repeated occurrence.
        void build_repeated_state(){
            m_rep = std::make_shared<repeated_state>();
            m_rep->iter_patterns = *m_ptr_triple_patterns;
            m_rep->veo_patterns = *m_ptr_triple_patterns;
            for(size_type i = 0; i < m_ptr_triple_patterns->size(); ++i){
                const triple_pattern &orig = (*m_ptr_triple_patterns)[i];
                const term_pattern* t[3] = {&orig.term_s, &orig.term_p, &orig.term_o};
                term_pattern* it_t[3] = {&m_rep->iter_patterns[i].term_s, &m_rep->iter_patterns[i].term_p,
                                         &m_rep->iter_patterns[i].term_o};
                term_pattern* veo_term[3] = {&m_rep->veo_patterns[i].term_s, &m_rep->veo_patterns[i].term_p,
                                          &m_rep->veo_patterns[i].term_o};
                uint64_t next_id = 255; //Internal ids go down from 255, skipping the ones used in this pattern
                for(size_type k = 1; k < 3; ++k){
                    if(!t[k]->is_variable) continue;
                    bool repeated = false;
                    for(size_type l = 0; l < k; ++l){
                        if(t[l]->is_variable && t[l]->value == t[k]->value) repeated = true;
                    }
                    if(!repeated) continue;
                    bool used = true;
                    while(used){
                        used = false;
                        for(size_type l = 0; l < 3; ++l){
                            if(t[l]->is_variable && t[l]->value == next_id) used = true;
                        }
                        for(size_type l = 0; l < k; ++l){ //Internal variables already assigned to this pattern
                            if(it_t[l]->is_variable && it_t[l]->value == next_id) used = true;
                        }
                        if(used) --next_id;
                    }
                    it_t[k]->value = next_id;
                    veo_term[k]->is_variable = false;
                    m_rep->list.push_back({{i, t[k]->value, next_id}});
                    --next_id;
                }
            }
        }

        //! Binds the internal variables of the repeated occurrences of a variable to c (the iterators already have the
        //! variable itself bound). If some occurrence does not match, nothing stays bound and it returns false.
        inline bool down_repeated(const vector<pair<ltj_iter_type*, var_type>> &reps, const value_type c){
            size_type k = 0;
            for(; k < reps.size(); ++k){
                ltj_iter_type &iter = *reps[k].first;
                const value_type v = iter.leap(reps[k].second, c);
                iter.leap_done();
                if(v != c) break;
                iter.down(reps[k].second, c);
            }
            if(k == reps.size()) return true;
            up_repeated(reps, k);
            return false;
        }

        //! Repeated occurrences of x_j inside a pattern (empty if there are none). Only used when m_rep != null.
        inline const vector<pair<ltj_iter_type*, var_type>>& repeated_of(const var_type x_j) const {
            static const vector<pair<ltj_iter_type*, var_type>> none;
            const auto it = m_rep->reps.find(x_j);
            return (it == m_rep->reps.end()) ? none : it->second;
        }

        //! Unbinds the internal variables of the first n repeated occurrences.
        inline void up_repeated(const vector<pair<ltj_iter_type*, var_type>> &reps, const size_type n){
            for(size_type k = n; k > 0; --k){
                reps[k-1].first->up(reps[k-1].second);
            }
        }

        inline void add_var_to_iterator(const var_type var, ltj_iter_type* ptr_iterator){
            auto it =  m_var_to_iterators.find(var);
            if(it != m_var_to_iterators.end()){
                it->second.push_back(ptr_iterator);
            }else{
                vector<ltj_iter_type*> vec = {ptr_iterator};
                m_var_to_iterators.insert({var, vec});
            }
        }

        void from_id_to_str(tuple_type &t, tuple_str_type &t_str, const std::vector<bool> &in_p,
                         dict::basic_map &dict_so, dict::basic_map &dict_p) {
              for(auto &p : t) {
                  if(in_p[p.first]) {
                      t_str[p.first] = dict_p.extract(p.second);
                  }else {
                      t_str[p.first] = dict_so.extract(p.second);
                  }
              }
        }

    public:


        ltj_algorithm() = default;

        ltj_algorithm(const vector<triple_pattern>* triple_patterns, index_scheme_type* ring){

            m_ptr_triple_patterns = triple_patterns;
            m_ptr_ring = ring;

            const vector<triple_pattern>* ptr_iter_patterns = m_ptr_triple_patterns;
            const vector<triple_pattern>* ptr_veo_patterns = m_ptr_triple_patterns;
            if(has_repeated()){
                build_repeated_state();
                ptr_iter_patterns = &m_rep->iter_patterns;
                ptr_veo_patterns = &m_rep->veo_patterns;
            }

            size_type i = 0;
            m_iterators.reserve(ptr_iter_patterns->size());
            for(const auto& iter_triple : *ptr_iter_patterns){
                const triple_pattern &triple = (*ptr_veo_patterns)[i]; //Same as iter_triple without repetitions
                //Bulding iterators
                m_iterators.emplace_back(ltj_iter_type(&iter_triple, m_ptr_ring));
                if(m_iterators[i].is_empty()){
                    m_is_empty = true;
                    return;
                }

                //For each variable we add the pointers to its iterators
                if(triple.o_is_variable()){
                    add_var_to_iterator(triple.term_o.value, &(m_iterators[i]));
                }
                if(triple.p_is_variable()){
                    add_var_to_iterator(triple.term_p.value, &(m_iterators[i]));
                }
                if(triple.s_is_variable()){
                    add_var_to_iterator(triple.term_s.value, &(m_iterators[i]));
                }
                ++i;
            }

            //Pointers to the iterators, like m_var_to_iterators: a copy behaves as it does without repetitions
            if(m_rep){
                for(const auto &r : m_rep->list){
                    m_rep->reps[(var_type) r[1]].emplace_back(&m_iterators[r[0]], (var_type) r[2]);
                }
                vector<array<uint64_t, 3>>().swap(m_rep->list); //Not needed any more
            }

            m_veo = veo_type(ptr_veo_patterns, &m_iterators, &m_var_to_iterators, m_ptr_ring);

        }

        //! Copy constructor
        ltj_algorithm(const ltj_algorithm &o) {
            copy(o);
        }

        //! Move constructor
        ltj_algorithm(ltj_algorithm &&o) {
            *this = move(o);
        }

        //! Copy Operator=
        ltj_algorithm &operator=(const ltj_algorithm &o) {
            if (this != &o) {
                copy(o);
            }
            return *this;
        }

        //! Move Operator=
        ltj_algorithm &operator=(ltj_algorithm &&o) {
            if (this != &o) {
                m_ptr_triple_patterns = move(o.m_ptr_triple_patterns);
                m_veo = move(o.m_veo);
                m_ptr_ring = move(o.m_ptr_ring);
                m_iterators = move(o.m_iterators);
                m_var_to_iterators = move(o.m_var_to_iterators);
                m_is_empty = o.m_is_empty;
                m_rep = move(o.m_rep);
            }
            return *this;
        }

        void swap(ltj_algorithm &o) {
            std::swap(m_ptr_triple_patterns, o.m_ptr_triple_patterns);
            std::swap(m_veo, o.m_veo);
            std::swap(m_ptr_ring, o.m_ptr_ring);
            std::swap(m_iterators, o.m_iterators);
            std::swap(m_var_to_iterators, o.m_var_to_iterators);
            std::swap(m_is_empty, o.m_is_empty);
            std::swap(m_rep, o.m_rep);
        }


        /**
        *
        * @param res               Results
        * @param limit_results     Limit of results
        * @param timeout_seconds   Timeout in seconds
        */
        template<class results_type>
        void join(/*vector<tuple_type> &res,*/
                  results_type &res,
                  const size_type limit_results = 0, const size_type timeout_seconds = 0){
            if(m_is_empty) return;
            time_point_type start = chrono::high_resolution_clock::now();
            tuple_type t(m_veo.size());
            if(m_rep) search_rep(0, t, res, start, limit_results, timeout_seconds);
            else search(0, t, res, start, limit_results, timeout_seconds);
        };

        template<class results_type>
        void join_v2(/*vector<tuple_type> &res,*/
                  results_type &res,
                  const size_type limit_results = 0, const size_type timeout_seconds = 0){
            if(m_is_empty) return;
            time_point_type start = chrono::high_resolution_clock::now();
            tuple_type t(m_veo.size());
            if(m_rep) search_v2_rep(0, t, res, start, limit_results, timeout_seconds);
            else search_v2(0, t, res, start, limit_results, timeout_seconds);
        };

        /**
        *
        * @param res               Results
        * @param limit_results     Limit of results
        * @param timeout_seconds   Timeout in seconds
        */
        template<class results_type>
        void join_str(/*vector<tuple_type> &res,*/
                  results_type &res,
                  const std::vector<bool> &in_p,
                  dict::basic_map &dict_so, dict::basic_map &dict_p,
                  const size_type limit_results = 0, const size_type timeout_seconds = 0){
            if(m_is_empty) return;
            time_point_type start = chrono::high_resolution_clock::now();
            tuple_type t(m_veo.size());
            tuple_str_type t_str(m_veo.size());
            if(m_rep) search_str_rep(0, t, t_str, res, in_p, dict_so, dict_p, start, limit_results, timeout_seconds);
            else search_str(0, t, t_str, res, in_p, dict_so, dict_p, start, limit_results, timeout_seconds);
        };

        /**
         *
         * @param j                 Index of the variable
         * @param tuple             Tuple of the current search
         * @param res               Results
         * @param start             Initial time to check timeout
         * @param limit_results     Limit of results
         * @param timeout_seconds   Timeout in seconds
         */
        template<class results_type>
        bool search_str(const size_type j, tuple_type &tuple, tuple_str_type &t_str,
                        results_type &res,
                        const std::vector<bool> &in_p,
                        dict::basic_map &dict_so, dict::basic_map &dict_p,
                        const time_point_type start,
                        const size_type limit_results = 0, const size_type timeout_seconds = 0){

            //(Optional) Check timeout
            if(timeout_expired(start, timeout_seconds)){
                return false;
            }

            //(Optional) Check limit
            if(limit_results > 0 && res.size() == limit_results) {
                return false;
            }

            if(j == m_veo.size()){
                //Report results
                //res.emplace_back(tuple);
                from_id_to_str(tuple, t_str, in_p, dict_so, dict_p);
                res.add(t_str);
            }else{
                var_type x_j = m_veo.next();
                //cout << "Variable: " << (uint64_t) x_j << endl;
                //cout << (uint64_t) x_j << endl;
                vector<ltj_iter_type*>& itrs = m_var_to_iterators[x_j];
                bool ok;
                if(itrs.size() == 1 && itrs[0]->in_last_level()) {//Lonely variables
                    //cout << "Seeking (last level)" << endl;
                    auto results = itrs[0]->seek_all(x_j);
                    //cout << "Results: " << results.size() << endl;
                    //cout << "Seek (last level): (" << (uint64_t) x_j << ": size=" << results.size() << ")" <<endl;
                    for (const auto &c : results) {
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the trie by setting x_j = c (\mu(t_i) in paper)
                        itrs[0]->down(x_j, c);
                        m_veo.down();
                        //2. Search with the next variable x_{j+1}
                        ok = search_str(j + 1, tuple, t_str, res, in_p, dict_so, dict_p, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        //4. Going up in the trie by removing x_j = c
                        itrs[0]->up(x_j);
                        m_veo.up();
                    }
                }else {
                    value_type c = seek(x_j);
                    //cout << "Seek (init): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    while (c != 0) { //If empty c=0
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the tries by setting x_j = c (\mu(t_i) in paper)
                        for (ltj_iter_type* iter : itrs) {
                            iter->down(x_j, c);
                        }
                        m_veo.down();
                        //3. Search with the next variable x_{j+1}
                        ok = search_str(j + 1, tuple, t_str, res, in_p, dict_so, dict_p, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        //4. Going up in the tries by removing x_j = c
                        for (ltj_iter_type *iter : itrs) {
                            iter->up(x_j);
                        }
                        m_veo.up();
                        //5. Next constant for x_j
                        c = seek(x_j, c + 1);
                        //cout << "Seek (bucle): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    }
                }
                m_veo.done();
            }
            return true;
        };

        /**
         *
         * @param j                 Index of the variable
         * @param tuple             Tuple of the current search
         * @param res               Results
         * @param start             Initial time to check timeout
         * @param limit_results     Limit of results
         * @param timeout_seconds   Timeout in seconds
         */
        template<class results_type>
        bool search(const size_type j, tuple_type &tuple, results_type &res,
                    const time_point_type start,
                    const size_type limit_results = 0, const size_type timeout_seconds = 0){

            //(Optional) Check timeout
            if(timeout_expired(start, timeout_seconds)){
                return false;
            }

            //(Optional) Check limit
            if(limit_results > 0 && res.size() == limit_results) {
                return false;
            }

            if(j == m_veo.size()){
                //Report results
                //res.emplace_back(tuple);
                res.add(tuple);
#if EXPT_TIME_SOL
                if(res.size() % 1000 == 0){
                    time_point_type stop = chrono::high_resolution_clock::now();
                    auto sec = chrono::duration_cast<chrono::seconds>(stop-start).count();
                    std::cerr << res.size() << ";" << sec << std::endl;
                }
#endif
                /*cout << "Add result" << endl;
                for(const auto &dat : tuple){
                    cout << "{" << (uint64_t) dat.first << "=" << dat.second << "} ";
                }
                cout << endl;*/
            }else{
                var_type x_j = m_veo.next();
                //cout << "Variable: " << (uint64_t) x_j << endl;
                //cout << (uint64_t) x_j << endl;
                vector<ltj_iter_type*>& itrs = m_var_to_iterators[x_j];
                bool ok;
                if(itrs.size() == 1 && itrs[0]->in_last_level()) {//Lonely variables
                    //cout << "Seeking (last level)" << endl;
                    auto results = itrs[0]->seek_all(x_j);
                    //cout << "Results: " << results.size() << endl;
                    //cout << "Seek (last level): (" << (uint64_t) x_j << ": size=" << results.size() << ")" <<endl;
                    for (const auto &c : results) {
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the trie by setting x_j = c (\mu(t_i) in paper)
                        itrs[0]->down(x_j, c);
                        m_veo.down();
                        //2. Search with the next variable x_{j+1}
                        ok = search(j + 1, tuple, res, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        //4. Going up in the trie by removing x_j = c
                        itrs[0]->up(x_j);
                        m_veo.up();
                    }
                }else {
                    value_type c = seek(x_j);
                    //cout << "Seek (init): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    while (c != 0) { //If empty c=0
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the tries by setting x_j = c (\mu(t_i) in paper)
                        for (ltj_iter_type* iter : itrs) {
                            iter->down(x_j, c);
                        }
                        m_veo.down();
                        //3. Search with the next variable x_{j+1}
                        ok = search(j + 1, tuple, res, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        //4. Going up in the tries by removing x_j = c
                        for (ltj_iter_type *iter : itrs) {
                            iter->up(x_j);
                        }
                        m_veo.up();
                        //5. Next constant for x_j
                        c = seek(x_j, c + 1);
                        //cout << "Seek (bucle): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    }
                }
                m_veo.done();
            }
            return true;
        };

        static bool compare_iterator(ltj_iter_type *iter1, ltj_iter_type *iter2) {
            return iter1->interval_length() < iter2->interval_length();
        }

          /**
         *
         * @param j                 Index of the variable
         * @param tuple             Tuple of the current search
         * @param res               Results
         * @param start             Initial time to check timeout
         * @param limit_results     Limit of results
         * @param timeout_seconds   Timeout in seconds
         */
        template<class results_type>
        bool search_v2(const size_type j, tuple_type &tuple, results_type &res,
                    const time_point_type start,
                    const size_type limit_results = 0, const size_type timeout_seconds = 0){

            //(Optional) Check timeout
            if(timeout_expired(start, timeout_seconds)){
                return false;
            }

            //(Optional) Check limit
            if(limit_results > 0 && res.size() == limit_results) {
                return false;
            }

            if(j == m_veo.size()){
                //Report results
                //res.emplace_back(tuple);
                res.add(tuple);
#if EXPT_TIME_SOL
                if(res.size() % 1000 == 0){
                    time_point_type stop = chrono::high_resolution_clock::now();
                    auto sec = chrono::duration_cast<chrono::seconds>(stop-start).count();
                    std::cerr << res.size() << ";" << sec << std::endl;
                }
#endif
                /*cout << "Add result" << endl;
                for(const auto &dat : tuple){
                    cout << "{" << (uint64_t) dat.first << "=" << dat.second << "} ";
                }
                cout << endl;*/
            }else{
                var_type x_j = m_veo.next();
                //cout << "Variable: " << (uint64_t) x_j << endl;
                //cout << (uint64_t) x_j << endl;
                vector<ltj_iter_type*>& itrs = m_var_to_iterators[x_j];
                bool ok;
                if(itrs.size() == 1 && itrs[0]->in_last_level()) {//Lonely variables
                    //cout << "Seeking (last level)" << endl;
                    auto results = itrs[0]->seek_all(x_j);
                    //cout << "Results: " << results.size() << endl;
                    //cout << "Seek (last level): (" << (uint64_t) x_j << ": size=" << results.size() << ")" <<endl;
                    for (const auto &c : results) {
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the trie by setting x_j = c (\mu(t_i) in paper)
                        itrs[0]->down(x_j, c);
                        m_veo.down();
                        //2. Search with the next variable x_{j+1}
                        ok = search_v2(j + 1, tuple, res, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        //4. Going up in the trie by removing x_j = c
                        itrs[0]->up(x_j);
                        m_veo.up();
                    }
                }else {
                    std::vector<ltj_iter_type*> sorted_itrs = itrs; //copy iterators to sort them by interval length
                    std::sort(sorted_itrs.begin(), sorted_itrs.end(),
                              [x_j](ltj_iter_type *iter1, ltj_iter_type *iter2) {
                                  return iter1->interval_length(x_j) < iter2->interval_length(x_j);
                              });
                    value_type c = seek(sorted_itrs, x_j);
                    //cout << "Seek (init): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    while (c != 0) { //If empty c=0
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the tries by setting x_j = c (\mu(t_i) in paper)
                        for (ltj_iter_type* iter : sorted_itrs) {
                            iter->down(x_j, c);
                        }
                        m_veo.down();
                        //3. Search with the next variable x_{j+1}
                        ok = search_v2(j + 1, tuple, res, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        //4. Going up in the tries by removing x_j = c
                        for (ltj_iter_type *iter : sorted_itrs) {
                            iter->up(x_j);
                        }
                        m_veo.up();
                        //5. Next constant for x_j
                        c = seek(sorted_itrs, x_j, c + 1);
                        //cout << "Seek (bucle): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    }
                }
                m_veo.done();
            }
            return true;
        };


        //! Same as search_str, search and search_v2 (the code above) for a query with a variable repeated inside a pattern
        //! (m_rep != null, chosen once in join*): the repeated occurrences are checked when a variable is bound, and
        //! rejected candidates also check the timeout. They are separate functions so that search* stay as in master.
        template<class results_type>
        bool search_str_rep(const size_type j, tuple_type &tuple, tuple_str_type &t_str,
                        results_type &res,
                        const std::vector<bool> &in_p,
                        dict::basic_map &dict_so, dict::basic_map &dict_p,
                        const time_point_type start,
                        const size_type limit_results = 0, const size_type timeout_seconds = 0){

            //(Optional) Check timeout
            if(timeout_expired(start, timeout_seconds)){
                return false;
            }

            //(Optional) Check limit
            if(limit_results > 0 && res.size() == limit_results) {
                return false;
            }

            if(j == m_veo.size()){
                //Report results
                //res.emplace_back(tuple);
                from_id_to_str(tuple, t_str, in_p, dict_so, dict_p);
                res.add(t_str);
            }else{
                var_type x_j = m_veo.next();
                //cout << "Variable: " << (uint64_t) x_j << endl;
                //cout << (uint64_t) x_j << endl;
                vector<ltj_iter_type*>& itrs = m_var_to_iterators[x_j];
                bool ok;
                if(itrs.size() == 1 && itrs[0]->in_last_level()) {//Lonely variables
                    //cout << "Seeking (last level)" << endl;
                    auto results = itrs[0]->seek_all(x_j);
                    //cout << "Results: " << results.size() << endl;
                    //cout << "Seek (last level): (" << (uint64_t) x_j << ": size=" << results.size() << ")" <<endl;
                    for (const auto &c : results) {
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the trie by setting x_j = c (\mu(t_i) in paper)
                        itrs[0]->down(x_j, c);
                        m_veo.down();
                        //2. Search with the next variable x_{j+1}
                        ok = search_str_rep(j + 1, tuple, t_str, res, in_p, dict_so, dict_p, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        //4. Going up in the trie by removing x_j = c
                        itrs[0]->up(x_j);
                        m_veo.up();
                    }
                }else {
                    const vector<pair<ltj_iter_type*, var_type>> &reps = repeated_of(x_j);
                    value_type c = seek(x_j);
                    //cout << "Seek (init): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    while (c != 0) { //If empty c=0
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the tries by setting x_j = c (\mu(t_i) in paper)
                        for (ltj_iter_type* iter : itrs) {
                            iter->down(x_j, c);
                        }
                    //2b. Repeated occurrences of x_j inside a pattern must also match c
                    const bool matched = down_repeated(reps, c);
                    if(matched) {
                        m_veo.down();
                        //3. Search with the next variable x_{j+1}
                        ok = search_str_rep(j + 1, tuple, t_str, res, in_p, dict_so, dict_p, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        up_repeated(reps, reps.size());
                    }else if(timeout_expired(start, timeout_seconds)){ //Rejected candidates do not reach search*
                        return false;
                    }
                        //4. Going up in the tries by removing x_j = c
                        for (ltj_iter_type *iter : itrs) {
                            iter->up(x_j);
                        }
                    if(matched) m_veo.up();
                        //5. Next constant for x_j
                        c = seek(x_j, c + 1);
                        //cout << "Seek (bucle): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    }
                }
                m_veo.done();
            }
            return true;
        };

        template<class results_type>
        bool search_rep(const size_type j, tuple_type &tuple, results_type &res,
                    const time_point_type start,
                    const size_type limit_results = 0, const size_type timeout_seconds = 0){

            //(Optional) Check timeout
            if(timeout_expired(start, timeout_seconds)){
                return false;
            }

            //(Optional) Check limit
            if(limit_results > 0 && res.size() == limit_results) {
                return false;
            }

            if(j == m_veo.size()){
                //Report results
                //res.emplace_back(tuple);
                res.add(tuple);
#if EXPT_TIME_SOL
                if(res.size() % 1000 == 0){
                    time_point_type stop = chrono::high_resolution_clock::now();
                    auto sec = chrono::duration_cast<chrono::seconds>(stop-start).count();
                    std::cerr << res.size() << ";" << sec << std::endl;
                }
#endif
                /*cout << "Add result" << endl;
                for(const auto &dat : tuple){
                    cout << "{" << (uint64_t) dat.first << "=" << dat.second << "} ";
                }
                cout << endl;*/
            }else{
                var_type x_j = m_veo.next();
                //cout << "Variable: " << (uint64_t) x_j << endl;
                //cout << (uint64_t) x_j << endl;
                vector<ltj_iter_type*>& itrs = m_var_to_iterators[x_j];
                bool ok;
                if(itrs.size() == 1 && itrs[0]->in_last_level()) {//Lonely variables
                    //cout << "Seeking (last level)" << endl;
                    auto results = itrs[0]->seek_all(x_j);
                    //cout << "Results: " << results.size() << endl;
                    //cout << "Seek (last level): (" << (uint64_t) x_j << ": size=" << results.size() << ")" <<endl;
                    for (const auto &c : results) {
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the trie by setting x_j = c (\mu(t_i) in paper)
                        itrs[0]->down(x_j, c);
                        m_veo.down();
                        //2. Search with the next variable x_{j+1}
                        ok = search_rep(j + 1, tuple, res, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        //4. Going up in the trie by removing x_j = c
                        itrs[0]->up(x_j);
                        m_veo.up();
                    }
                }else {
                    const vector<pair<ltj_iter_type*, var_type>> &reps = repeated_of(x_j);
                    value_type c = seek(x_j);
                    //cout << "Seek (init): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    while (c != 0) { //If empty c=0
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the tries by setting x_j = c (\mu(t_i) in paper)
                        for (ltj_iter_type* iter : itrs) {
                            iter->down(x_j, c);
                        }
                    //2b. Repeated occurrences of x_j inside a pattern must also match c
                    const bool matched = down_repeated(reps, c);
                    if(matched) {
                        m_veo.down();
                        //3. Search with the next variable x_{j+1}
                        ok = search_rep(j + 1, tuple, res, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        up_repeated(reps, reps.size());
                    }else if(timeout_expired(start, timeout_seconds)){ //Rejected candidates do not reach search*
                        return false;
                    }
                        //4. Going up in the tries by removing x_j = c
                        for (ltj_iter_type *iter : itrs) {
                            iter->up(x_j);
                        }
                    if(matched) m_veo.up();
                        //5. Next constant for x_j
                        c = seek(x_j, c + 1);
                        //cout << "Seek (bucle): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    }
                }
                m_veo.done();
            }
            return true;
        };

        template<class results_type>
        bool search_v2_rep(const size_type j, tuple_type &tuple, results_type &res,
                    const time_point_type start,
                    const size_type limit_results = 0, const size_type timeout_seconds = 0){

            //(Optional) Check timeout
            if(timeout_expired(start, timeout_seconds)){
                return false;
            }

            //(Optional) Check limit
            if(limit_results > 0 && res.size() == limit_results) {
                return false;
            }

            if(j == m_veo.size()){
                //Report results
                //res.emplace_back(tuple);
                res.add(tuple);
#if EXPT_TIME_SOL
                if(res.size() % 1000 == 0){
                    time_point_type stop = chrono::high_resolution_clock::now();
                    auto sec = chrono::duration_cast<chrono::seconds>(stop-start).count();
                    std::cerr << res.size() << ";" << sec << std::endl;
                }
#endif
                /*cout << "Add result" << endl;
                for(const auto &dat : tuple){
                    cout << "{" << (uint64_t) dat.first << "=" << dat.second << "} ";
                }
                cout << endl;*/
            }else{
                var_type x_j = m_veo.next();
                //cout << "Variable: " << (uint64_t) x_j << endl;
                //cout << (uint64_t) x_j << endl;
                vector<ltj_iter_type*>& itrs = m_var_to_iterators[x_j];
                bool ok;
                if(itrs.size() == 1 && itrs[0]->in_last_level()) {//Lonely variables
                    //cout << "Seeking (last level)" << endl;
                    auto results = itrs[0]->seek_all(x_j);
                    //cout << "Results: " << results.size() << endl;
                    //cout << "Seek (last level): (" << (uint64_t) x_j << ": size=" << results.size() << ")" <<endl;
                    for (const auto &c : results) {
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the trie by setting x_j = c (\mu(t_i) in paper)
                        itrs[0]->down(x_j, c);
                        m_veo.down();
                        //2. Search with the next variable x_{j+1}
                        ok = search_v2_rep(j + 1, tuple, res, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        //4. Going up in the trie by removing x_j = c
                        itrs[0]->up(x_j);
                        m_veo.up();
                    }
                }else {
                    std::vector<ltj_iter_type*> sorted_itrs = itrs; //copy iterators to sort them by interval length
                    std::sort(sorted_itrs.begin(), sorted_itrs.end(),
                              [x_j](ltj_iter_type *iter1, ltj_iter_type *iter2) {
                                  return iter1->interval_length(x_j) < iter2->interval_length(x_j);
                              });
                    const vector<pair<ltj_iter_type*, var_type>> &reps = repeated_of(x_j);
                    value_type c = seek(sorted_itrs, x_j);
                    //cout << "Seek (init): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    while (c != 0) { //If empty c=0
                        //1. Adding result to tuple
                        tuple[j] = {x_j, c};
                        //2. Going down in the tries by setting x_j = c (\mu(t_i) in paper)
                        for (ltj_iter_type* iter : sorted_itrs) {
                            iter->down(x_j, c);
                        }
                    //2b. Repeated occurrences of x_j inside a pattern must also match c
                    const bool matched = down_repeated(reps, c);
                    if(matched) {
                        m_veo.down();
                        //3. Search with the next variable x_{j+1}
                        ok = search_v2_rep(j + 1, tuple, res, start, limit_results, timeout_seconds);
                        if(!ok) return false;
                        up_repeated(reps, reps.size());
                    }else if(timeout_expired(start, timeout_seconds)){ //Rejected candidates do not reach search*
                        return false;
                    }
                        //4. Going up in the tries by removing x_j = c
                        for (ltj_iter_type *iter : sorted_itrs) {
                            iter->up(x_j);
                        }
                    if(matched) m_veo.up();
                        //5. Next constant for x_j
                        c = seek(sorted_itrs, x_j, c + 1);
                        //cout << "Seek (bucle): (" << (uint64_t) x_j << ": " << c << ")" <<endl;
                    }
                }
                m_veo.done();
            }
            return true;
        };
        /**
         *
         * @param x_j   Variable
         * @param c     Constant. If it is unknown the value is -1
         * @return      The next constant that matches the intersection between the triples of x_j.
         *              If the intersection is empty, it returns 0.
         */

        value_type seek(const var_type x_j, value_type c=-1){
            vector<ltj_iter_type*>& itrs = m_var_to_iterators[x_j];
            value_type c_i, c_prev = 0, i = 0, n_ok = 0;
            while (true){
                //Compute leap for each triple that contains x_j
                //std::cout << "Leap of " << (::uint64_t) x_j << " in iterator: " << i << std::endl;
                if(c == -1){
                    c_i = itrs[i]->leap(x_j);
                }else{
                    c_i = itrs[i]->leap(x_j, c);
                }
                //std::cout << "Gets " << (::uint64_t) c_i << std::endl;
                if(c_i == 0) {
                    for(auto &itr : itrs){
                        itr->leap_done();
                    }
                    return 0; //Empty intersection
                }
                n_ok = (c_i == c_prev) ? n_ok + 1 : 1;
                if(n_ok == itrs.size()) return c_i;
                c = c_prev = c_i;
                i = (i+1 == itrs.size()) ? 0 : i+1;
            }
        }

        /*value_type seek(std::vector<ltj_iter_type*>& itrs, const var_type x_j, value_type c=-1) {
            value_type c_i = 0, i = 0;
            while (i < itrs.size()){
                //Compute leap for each triple that contains x_j
                //std::cout << "Leap of " << (::uint64_t) x_j << " in iterator: " << i << std::endl;
                c_i = (c == -1) ? itrs[i]->leap(x_j) : itrs[i]->leap(x_j, c);
                //std::cout << "Gets " << (::uint64_t) c_i << std::endl;
                if(c_i == 0) {
                    for(auto &itr : itrs){
                        itr->leap_done();
                    }
                    return 0; //Empty intersection
                }
                i = (i == 0 || c_i == c) ? i + 1 : 0;
                c = c_i;
            }
            return c_i;
        }*/

        /**
        * Seek avoiding recomputing the iterators that have already matched
        */
        value_type seek(std::vector<ltj_iter_type*>& itrs, const var_type x_j, value_type c = -1) {
            value_type c_i = (c == -1) ? itrs[0]->leap(x_j) : itrs[0]->leap(x_j, c);
            if (c_i == 0) {
                for(auto &itr : itrs){
                    itr->leap_done();
                }
                return 0;
            }
            c = c_i;
            size_type i = 1, match = 0;
            while (i < itrs.size()){
                if (i == match) {
                    ++i;
                    continue;
                }
                c_i = itrs[i]->leap(x_j, c);
                if (c_i == 0) {
                    for(auto &itr : itrs){
                        itr->leap_done();
                    }
                    return 0;
                }
                if (c_i == c ) {
                    ++i;
                }else {
                    match = i;
                    i = 0;
                }
                c = c_i;
            }
            return c_i;
        }


        void print_veo(unordered_map<uint8_t, string> &ht){
            cout << "veo: ";
            for(uint64_t j = 0; j < m_veo.size(); ++j){
                cout << "?" << ht[m_veo.next()] << " ";
            }
            cout << endl;
        }

        void print_query(unordered_map<uint8_t, string> &ht){
            cout << "Query: " << endl;
            for(size_type i = 0; i <  m_ptr_triple_patterns->size(); ++i){
                m_ptr_triple_patterns->at(i).print(ht);
                if(i < m_ptr_triple_patterns->size()-1){
                    cout << " . ";
                }
            }
            cout << endl;
        }

        void print_results(vector<tuple_type> &res, unordered_map<uint8_t, string> &ht){
            cout << "Results: " << endl;
            uint64_t i = 1;
            for(tuple_type &tuple :  res){
                cout << "[" << i << "]: ";
                for(pair<var_type, value_type> &pair : tuple){
                    cout << "?" << ht[pair.first] << "=" << pair.second << " ";
                }
                cout << endl;
                ++i;
            }
        }


    };
}

#endif //RING_LTJ_ALGORITHM_HPP