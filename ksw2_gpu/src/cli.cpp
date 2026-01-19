#include <cstdio>
#include <string>
#include <unistd.h>
#include <zlib.h>
#include <chrono>
#include <iostream>
#include <vector>
#include <cassert>
#include <numeric> 
#include <algorithm>
#include "ksw2.h"
#include "kseq.h"
KSEQ_INIT(gzFile, gzread)

#ifdef HAVE_GABA
#include "gaba.h"
#endif

#ifdef HAVE_PARASAIL
#include "parasail.h"
#endif

#define CHECK(call)																			\
{																							\
	const hipError_t err = call;															\
	if (err != hipSuccess){																	\
		printf("GPU Error - %s:%d '%s'\n", __FILE__, __LINE__, hipGetErrorString(err)); 	\
		exit(1);																			\
	}																						\
}

#define THRESHOLD 20000

#define CHECK_KERNELCALL()																	\
{																							\
	const hipError_t err = hipGetLastError();												\
	if (err != hipSuccess){																	\
		printf("GPU Error - %s:%d '%s'\n", __FILE__, __LINE__, hipGetErrorString(err)); 	\
		exit(1);																			\
	}																						\
}

unsigned char seq_nt4_table[256] = {
	0, 1, 2, 3,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,
	4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 0, 4, 1,  4, 4, 4, 2,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  3, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 0, 4, 1,  4, 4, 4, 2,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  3, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4, 
	4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4,  4, 4, 4, 4
};

double diff = 0.0;
uint64_t cells = 0;

static void ksw_gen_simple_mat(int m, int8_t *mat, int8_t a, int8_t b)
{
	// setup 5x5 matrix (25 elements in total) with match and mismatch scores 
	// used in the alignment to retrieve scores
	// 5x5 to account for 5 chars (A, C, G, T, N)
	int i, j;
	a = a < 0? -a : a; // positive scores only
	b = b > 0? -b : b; // positive scores only
	for (i = 0; i < m - 1; ++i) { // stop at 4th row
		for (j = 0; j < m - 1; ++j) // stop at 4th column
			mat[i * m + j] = i == j? a : b; // match if along diagonal, mismatch otherwise
		mat[i * m + m - 1] = 0; // last element set to 0
	}
	for (j = 0; j < m; ++j)
		mat[(m - 1) * m + j] = 0; // last column set to 0
}

static void global_aln(const char *algo, void *km, const char *qseq_, const char *tseq_, int8_t m, int8_t *mat, int8_t q, int8_t e, int8_t q2, int8_t e2,
					   int w, int zdrop, int flag, ksw_extz_t *ez, int8_t junc_pen, std::vector<std::string>& query_batch, std::vector<std::string>& target_batch, uint64_t avail, uint64_t* required, bool last)
{
	int i, qlen, tlen;
	uint8_t *qseq, *tseq;
	ez->max_q = ez->max_t = ez->mqe_t = ez->mte_q = -1;
	ez->max = 0, ez->mqe = ez->mte = KSW_NEG_INF;
	ez->n_cigar = 0;
	qlen = strlen(qseq_);
	tlen = strlen(tseq_);
	qseq = (uint8_t*)calloc(qlen + 33, 1); // 32 for gaba
	tseq = (uint8_t*)calloc(tlen + 33, 1);
	for (i = 0; i < qlen; ++i)
		qseq[i] = seq_nt4_table[(uint8_t)qseq_[i]]; // conversion of sequence chars into 0/1/2/3/4
	for (i = 0; i < tlen; ++i)
		tseq[i] = seq_nt4_table[(uint8_t)tseq_[i]]; // conversion of sequence chars into 0/1/2/3/4
	
	// if (tlen >= THRESHOLD || qlen >= THRESHOLD){
	// 	free(qseq);
	// 	free(tseq);
	// 	return;
	// }
	
	// FSM for algorithm selection
	if (strcmp(algo, "gg") == 0) {
		if (flag & KSW_EZ_SCORE_ONLY) ez->score = ksw_gg(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, w, 0, 0, 0);
		else ez->score = ksw_gg(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, w, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
	} else if (strcmp(algo, "gg2") == 0) {
		if (flag & KSW_EZ_SCORE_ONLY) ez->score = ksw_gg2(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, w, 0, 0, 0);
		else ez->score = ksw_gg2(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, w, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
	}
	else if (strcmp(algo, "gg2_sse") == 0)     ez->score = ksw_gg2_sse(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, w, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
	else if (strcmp(algo, "extz") == 0)        ksw_extz(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, w, zdrop, flag, ez);
	else if (strcmp(algo, "extz2_sse") == 0) {
#ifdef EXTZ2_PRESET
		q = 4, e = 2, zdrop = 400;
#endif
		const auto start = std::chrono::high_resolution_clock::now();
		ksw_extz2_sse(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, w, zdrop, 0, flag, ez);
		const auto end = std::chrono::high_resolution_clock::now();
		std::chrono::duration<double> time = (end - start);
		diff += time.count();
	}
	else if (strcmp(algo, "extd") == 0)        ksw_extd(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, q2, e2, w, zdrop, flag, ez);
	else if (strcmp(algo, "extd2_sse") == 0) {
#ifdef EXTD2_PRESET		
		// Default minimap2 settings
		int8_t a = 2, b = 4, q = 4, e = 2, q2 = 24, e2 = 1;
		int zdrop = 400;
		ksw_gen_simple_mat(5, mat, a, -b);
#endif
		const auto start = std::chrono::high_resolution_clock::now();
		ksw_extd2_sse(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, q2, e2, w, zdrop, 0, flag, ez);	
		const auto end = std::chrono::high_resolution_clock::now();
		std::chrono::duration<double> time = (end - start);
		diff += time.count();
	}
	else if (strcmp(algo, "extf2_sse") == 0)   ksw_extf2_sse(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, mat[0], mat[1], e, w, zdrop, ez);
	else if (strcmp(algo, "exts2_sse") == 0) {
		int8_t mat[25];
#ifdef SPLICE_PRESET
		// Default minimap2 settings for spliced alignment 
		int8_t a = 2, b = 4, q = 4, e = 2, q2 = 24, noncan = 0;
		int flag = 0, zdrop = 400, junc_pen = 0, junc_bonus = 0; // w = 5, e2 = 9;
#else   // ksw2 default settings
		int8_t junc_bonus = 0, a = 1, b = 2, noncan = 4;
		q = 2, e = 1, q2 = 32;
#endif
		// Compute alignment
		const auto start = std::chrono::high_resolution_clock::now();
		ksw_gen_simple_mat(5, mat, a, b);
		ksw_exts2_sse(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, q2, noncan, zdrop, junc_bonus, junc_pen, flag|KSW_EZ_SPLICE_FOR|KSW_EZ_REV_CIGAR, 0, ez);
		const auto end = std::chrono::high_resolution_clock::now();
		std::chrono::duration<double> time = (end - start);
		diff += time.count();
	
	}
	else if (strcmp(algo, "extd2_gpu_packed") == 0) {
#ifdef EXTD2_PRESET		
		// Default minimap2 settings
		int8_t a = 2, b = 4, q = 4, e = 2, q2 = 24, e2 = 1;
		int zdrop = 400;
		ksw_gen_simple_mat(5, mat, a, -b);
#endif
		int w_tmp = w;
		if (w < 0) w_tmp = tlen > qlen? tlen : qlen;
		int tlen_ = (tlen + 15) / 16;														// round to multiple of 16
		int n_col_ = qlen < tlen? qlen : tlen;
    	n_col_ = ((n_col_ < w_tmp + 1? n_col_ : w_tmp + 1) + 15) / 16 + 1;              			// round to multiple of 16
		int qlen_ = (qlen + 15) / 16;

		cells += (qlen*tlen);

		uint64_t mem = 0;
		mem += 1 * sizeof(ksw_extz_gpu_t); 																		// score
		mem += (tlen_ * 16) * sizeof(int32_t); 															// H
		mem += (qlen_ * 16) * sizeof(char); 																// qseq
		mem += (tlen_ * 16) * sizeof(char);																// tseq
		mem += (tlen_  * 16) * 6 * sizeof(int8_t); 														// u, v, x, y, x2, y2
		mem += ((uint64_t)((qlen_ * 16) + (tlen_ * 16)) * n_col_ + 1) * 16 * sizeof(uint8_t);		// p
		mem += (4 * sizeof(uint32_t));																			// tlen ps, qlen ps, p ps, off ps
		mem += (4 * sizeof(int));																				// tlen, qlen
		if (!(flag&KSW_EZ_SCORE_ONLY)) mem += (qlen_ * 16 + tlen_ * 16 - 1) * 2 * sizeof(int); 		// off, off_end
		
		// std::cerr << avail << "\t" << *required << "\t" << mem << "\t" << query_batch.size() << std::endl;

		if(*required + mem < avail && !last){
			std::string seq;
			seq.resize(qlen);
			for (int i = 0; i < qlen; i++) seq[i] = qseq[qlen - 1 - i];
			query_batch.push_back(seq);
		
			seq.resize(tlen);
			for (int i = 0; i < tlen; i++) seq[i] = tseq[i];
			target_batch.push_back(seq);
		
			seq.clear();
		 	*required += mem;

		 	assert(*required>0);
		
			return;
		}

		// if(query_batch.size() < 1000) return;

		uint32_t num_align = query_batch.size();
		assert(query_batch.size() == target_batch.size());

		std::vector<ksw_extz_t> ez_v(num_align);
		std::vector<int>   		qlen_v(num_align, 0);
		std::vector<int>   		tlen_v(num_align, 0);
		std::vector<uint32_t>   qlen_rounded_v(num_align, 0);
		std::vector<uint32_t>   tlen_rounded_v(num_align, 0);
		std::vector<uint64_t>   p_rounded(num_align, (uint64_t)0);
		std::vector<uint32_t>   p_rounded_ps(num_align, (uint32_t)0);
		std::vector<uint32_t>   qlen_rounded_ps_v(num_align, (uint32_t)0);
		std::vector<uint32_t>   tlen_rounded_ps_v(num_align, (uint32_t)0);
		std::vector<uint32_t>   off_v(num_align, (uint64_t)0);
		std::vector<uint32_t>   off_ps_v(num_align, (uint32_t)0);

		ez_v.shrink_to_fit();
		qlen_v.shrink_to_fit();
		tlen_v.shrink_to_fit();
		qlen_rounded_v.shrink_to_fit();
		tlen_rounded_v.shrink_to_fit();
		p_rounded.shrink_to_fit();
		p_rounded_ps.shrink_to_fit();
		qlen_rounded_ps_v.shrink_to_fit();
		tlen_rounded_ps_v.shrink_to_fit();
		off_v.shrink_to_fit();
		off_ps_v.shrink_to_fit();

		uint64_t cumulative_qlen_rounded = 0;
		uint64_t cumulative_tlen_rounded = 0;
		uint64_t cumulative_p_rounded = 0;
		uint64_t cumulative_off = 0;
		
		std::transform(query_batch.begin(),  query_batch.end(),  qlen_v.begin(), [](std::string& str){return str.size();});
		std::transform(target_batch.begin(), target_batch.end(), tlen_v.begin(), [](std::string& str){return str.size();});
		std::transform(query_batch.begin(),  query_batch.end(),  qlen_rounded_v.begin(), [](std::string& str){return std::floor((str.size() + 15)/16) * 16;});
		std::transform(target_batch.begin(), target_batch.end(), tlen_rounded_v.begin(), [](std::string& str){return std::floor((str.size() + 15)/16) * 16;});
		
		cumulative_qlen_rounded = std::accumulate(qlen_rounded_v.begin(), qlen_rounded_v.end(), uint64_t(0));
		cumulative_tlen_rounded = std::accumulate(tlen_rounded_v.begin(), tlen_rounded_v.end(), uint64_t(0));

		std::vector<uint8_t> contiguous_qseq(cumulative_qlen_rounded, (uint64_t)0);
		std::vector<uint8_t> contiguous_tseq(cumulative_tlen_rounded, (uint64_t)0);

		uint64_t k = 0;
		for(int i = 0; i < num_align; i++){
			for(int j = 0; j < qlen_v[i]; j++){
				contiguous_qseq[k + j] = query_batch[i][j];
			}
			k += qlen_rounded_v[i];
		}

		k = 0;
		for(int i = 0; i < num_align; i++){
			for(int j = 0; j < tlen_v[i]; j++){
				contiguous_tseq[k + j] = target_batch[i][j];
			}
			k += tlen_rounded_v[i];
		}

		std::partial_sum(tlen_rounded_v.begin(), tlen_rounded_v.end() - 1, tlen_rounded_ps_v.begin() + 1);
		std::partial_sum(qlen_rounded_v.begin(), qlen_rounded_v.end() - 1, qlen_rounded_ps_v.begin() + 1);

		w_tmp = w;
		for(int i = 0; i < num_align; i++){
			if (w < 0) w_tmp = tlen_v[i] > qlen? tlen_v[i] : qlen_v[i];
			n_col_ = qlen_v[i] < tlen_v[i]? qlen_v[i] : tlen_v[i];
			n_col_ = ((n_col_ < w_tmp + 1? n_col_ : w_tmp + 1) + 15) / 16 + 1;              			// round to multiple of 16
			p_rounded[i] = ((uint64_t)(qlen_v[i] + tlen_v[i] - 1) * n_col_ + 1) * 16;
			w_tmp = w;
		}

		cumulative_p_rounded = std::accumulate(p_rounded.begin(), p_rounded.end(), uint64_t(0));
		
		std::partial_sum(p_rounded.begin(), p_rounded.end() - 1, p_rounded_ps.begin() + 1);

		for(int i = 0; i < num_align; i++){
			off_v[i] = (qlen_v[i] + tlen_v[i] - 1);
		}
		cumulative_off = std::accumulate(off_v.begin(), off_v.end(), uint64_t(0));
		std::partial_sum(off_v.begin(), off_v.end() - 1, off_ps_v.begin() + 1);

		uint8_t *qseq_d, *tseq_d;
		int8_t *mat_d;
		ksw_extz_t *ez_d;
		int32_t *H_d; 
		uint8_t *p_d;
		int *off_d = 0, *off_r_d = 0;
		int8_t *u_d, *v_d, *x_d, *y_d, *x2_d, *y2_d; //  *s_d; 
		int *tlen_d, *qlen_d;
		uint32_t *tlen_ps_d, *qlen_ps_d, *p_ps_d, *off_ps_d;

		// for(auto l : p_rounded_ps){
		// 	if(l < 0) std::cerr << l << " ";
		// }
		// std::cerr << std::endl;
		// 
		// std::cerr << cumulative_off << " " << cumulative_p_rounded << " " << cumulative_qlen_rounded << " " << cumulative_tlen_rounded << std::endl;

		int8_t min_sc, max_sc;
		for (int t = 1, max_sc = mat[0], min_sc = mat[1]; t < 25; ++t) { // set max_sc to maximum score in mat, and min_sc to minimum score in mat
			max_sc = max_sc > mat[t]? max_sc : mat[t];
			min_sc = min_sc < mat[t]? min_sc : mat[t];
		}

		CHECK(hipMalloc((void**)&mat_d, 25 * sizeof(int8_t))); 		
		CHECK(hipMemcpy(mat_d, mat, 25 * sizeof(uint8_t), hipMemcpyHostToDevice));

		std::cerr << num_align << " " << *required << " " << cumulative_off << " " << cumulative_p_rounded << " " << cumulative_qlen_rounded << " " << cumulative_tlen_rounded << std::endl;

		int tmp;
		if (q2 + e2 < q + e) tmp = q, q = q2, q2 = tmp, tmp = e, e = e2, e2 = tmp; // make sure q+e no larger than q2+e2

		CHECK(hipMalloc((void**)&ez_d,      num_align * sizeof(ksw_extz_t)));
		CHECK(hipMalloc((void**)&tlen_d,    num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&qlen_d,    num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&tlen_ps_d, num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&qlen_ps_d, num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&p_ps_d, 	num_align * sizeof(uint32_t)));
		
		CHECK(hipMalloc((void**)&qseq_d,    cumulative_qlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&tseq_d,    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&u_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&v_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&y_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x2_d, 	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&y2_d, 	    cumulative_tlen_rounded * sizeof(uint8_t)));
		// CHECK(hipMalloc((void**)&s_d,       cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&p_d,       cumulative_p_rounded    * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&H_d,       cumulative_tlen_rounded * sizeof(int32_t)));
		if (!(flag&KSW_EZ_SCORE_ONLY)){
			CHECK(hipMalloc((void**)&off_ps_d, 				num_align      * sizeof(uint32_t)));
			CHECK(hipMalloc((void**)&off_d,   				cumulative_off * sizeof(int)));
			CHECK(hipMalloc((void**)&off_r_d, 				cumulative_off * sizeof(int)));
			CHECK(hipMemcpy(off_ps_d, 	off_ps_v.data(),	num_align      * sizeof(uint32_t), hipMemcpyHostToDevice));
		}

		
		// auto start = std::chrono::high_resolution_clock::now();

		// CHECK(hipMemset(ez_d,   0,  num_align * sizeof(ksw_extz_t)));
		// CHECK(hipMemset(s_d,    0,  cumulative_tlen_rounded * sizeof(uint8_t)));
		// CHECK(hipMemset(p_d,    0,  cumulative_p_rounded * sizeof(uint8_t)));
		// CHECK(hipMemset(qseq_d, 0,  cumulative_qlen_rounded * sizeof(uint8_t)));
		// CHECK(hipMemset(tseq_d, 0,  cumulative_tlen_rounded * sizeof(uint8_t)));

		CHECK(hipMemcpy(qseq_d, 	contiguous_qseq.data(),  	cumulative_qlen_rounded * sizeof(uint8_t),  hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tseq_d, 	contiguous_tseq.data(), 	cumulative_tlen_rounded * sizeof(uint8_t),  hipMemcpyHostToDevice));
		CHECK(hipMemcpy(qlen_d, 	qlen_v.data(),          	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tlen_d, 	tlen_v.data(),          	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tlen_ps_d, 	tlen_rounded_ps_v.data(),	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(qlen_ps_d, 	qlen_rounded_ps_v.data(),	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(p_ps_d, 	p_rounded_ps.data(),		num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));

		

		CHECK(hipGetLastError());		

		auto start_k = std::chrono::high_resolution_clock::now();
	
		// for(int iter = 0; iter < 3; iter++){
		 	ksw_extd2_gpu_packed<<<num_align, BLOCK_DIM>>>(u_d, v_d, x_d, y_d, x2_d, y2_d, p_d, H_d, off_d, off_r_d, qlen_d, qseq_d, tlen_d, tseq_d, 
		 		mat_d, q, e, q2, e2, w, zdrop, 0, flag, ez_d, tlen_ps_d, qlen_ps_d, p_ps_d, off_ps_d, min_sc);
		// }

		CHECK(hipGetLastError());											
		CHECK(hipDeviceSynchronize());

		const auto end_k = std::chrono::high_resolution_clock::now();
		std::chrono::duration<double> time_k = (end_k - start_k);

		CHECK(hipMemcpy(ez_v.data(), ez_d, num_align * sizeof(ksw_extz_t), hipMemcpyDeviceToHost));
		int8_t *p_dhost;
		p_dhost = (int8_t*)malloc(cumulative_p_rounded    * sizeof(uint8_t));
		CHECK(hipMemcpy(p_dhost, p_d, cumulative_p_rounded    * sizeof(uint8_t), hipMemcpyDeviceToHost));
		
		diff += time_k.count(); // time.count();

		for(auto e : ez_v) 
			std::cout << "This score is from GPU: " << e.score << std::endl;

		CHECK(hipFree(qseq_d));
		CHECK(hipFree(tseq_d));
		CHECK(hipFree(ez_d));
		CHECK(hipFree(u_d));
		CHECK(hipFree(v_d));
		CHECK(hipFree(x_d));
		CHECK(hipFree(y_d));
		CHECK(hipFree(x2_d));
		CHECK(hipFree(y2_d));
		CHECK(hipFree(p_d));
		CHECK(hipFree(H_d));
		CHECK(hipFree(tlen_ps_d));
		CHECK(hipFree(qlen_ps_d));
		CHECK(hipFree(p_ps_d));
		if (!(flag&KSW_EZ_SCORE_ONLY)) {
			CHECK(hipFree(off_d)); 
			CHECK(hipFree(off_r_d));
			CHECK(hipFree(off_ps_d));
		}

		target_batch.clear();
		query_batch.clear();


		CHECK(hipFree(mat_d));
		
		*required = (25 * sizeof(int8_t));

		
		if(!last){
			std::string seq;
			seq.resize(qlen);
			for (int i = 0; i < qlen; i++) seq[i] = qseq[qlen - 1 - i];
			query_batch.push_back(seq);
		
			seq.resize(tlen);
			for (int i = 0; i < tlen; i++) seq[i] = tseq[i];
			target_batch.push_back(seq);
		
			seq.clear();
		
			*required += mem;
		}
		
	}
	else if (strcmp(algo, "extz2_gpu_multialign") == 0) {
#ifdef EXTZ2_PRESET
		q = 4, e = 2, zdrop = 400;
#endif
		int w_tmp = w;
		if (w < 0) w_tmp = tlen > qlen? tlen : qlen;
		int tlen_ = (tlen + 15) / 16;														// round to multiple of 16
		int n_col_ = qlen < tlen? qlen : tlen;
    	n_col_ = ((n_col_ < w_tmp + 1? n_col_ : w_tmp + 1) + 15) / 16 + 1;              			// round to multiple of 16
		int qlen_ = (qlen + 15) / 16;

		uint64_t mem = 0;
		mem += ((qlen_ + 1) * 16);
		mem += ((tlen_ + 1) * 16);
		mem += ((tlen_ + 1) * 16 * 5);
		mem += ((tlen_ + 1) * 16 * sizeof(int));
		mem += (((tlen + qlen - 1) * n_col_ + 1) * 16);
		mem += 4 * sizeof(uint64_t);
		mem += 2 * sizeof(int);
		if (!(flag&KSW_EZ_SCORE_ONLY)) mem += (qlen + tlen - 1) * 2 * sizeof(int);
		mem += sizeof(ksw_extz_gpu_t);

		if(*required + mem < avail && !last){
			std::string seq;
			seq.resize(qlen);
			for (int i = 0; i < qlen; i++) seq[i] = qseq[qlen - 1 - i];
			query_batch.push_back(seq);
		
			seq.resize(tlen);
			for (int i = 0; i < tlen; i++) seq[i] = tseq[i];
			target_batch.push_back(seq);
		
			seq.clear();
		
			*required += mem;
		
			return;
		}

		// if(query_batch.size() < 55) return;

		uint32_t num_align = query_batch.size();
		assert(query_batch.size() == target_batch.size());

		std::vector<ksw_extz_t> ez_v(num_align);
		std::vector<int>   		qlen_v(num_align, 0);
		std::vector<int>   		tlen_v(num_align, 0);
		std::vector<uint32_t>   qlen_rounded_v(num_align, 0);
		std::vector<uint32_t>   tlen_rounded_v(num_align, 0);
		std::vector<uint64_t>     p_rounded(num_align, 0);
		std::vector<uint64_t>     p_rounded_ps(num_align, 0);
		std::vector<uint64_t>     qlen_rounded_ps_v(num_align, 0);
		std::vector<uint64_t>     tlen_rounded_ps_v(num_align, 0);
		std::vector<uint64_t>     off_v(num_align, 0);
		std::vector<uint64_t>     off_ps_v(num_align, 0);

		ez_v.shrink_to_fit();
		qlen_v.shrink_to_fit();
		tlen_v.shrink_to_fit();
		qlen_rounded_v.shrink_to_fit();
		tlen_rounded_v.shrink_to_fit();
		p_rounded.shrink_to_fit();
		p_rounded_ps.shrink_to_fit();
		qlen_rounded_ps_v.shrink_to_fit();
		tlen_rounded_ps_v.shrink_to_fit();
		off_v.shrink_to_fit();
		off_ps_v.shrink_to_fit();

		uint64_t cumulative_qlen_rounded = 0, cumulative_tlen_rounded = 0, cumulative_p_rounded = 0, cumulative_off = 0;
		
		std::transform(query_batch.begin(),  query_batch.end(),  qlen_v.begin(), [](std::string& str){return str.size();});
		std::transform(target_batch.begin(), target_batch.end(), tlen_v.begin(), [](std::string& str){return str.size();});
		std::transform(query_batch.begin(),  query_batch.end(),  qlen_rounded_v.begin(), [](std::string& str){return std::floor((str.size() + 15)/16 + 1) * 16;});
		std::transform(target_batch.begin(), target_batch.end(), tlen_rounded_v.begin(), [](std::string& str){return std::floor((str.size() + 15)/16 + 1) * 16;});
		
		cumulative_qlen_rounded = std::accumulate(qlen_rounded_v.begin(), qlen_rounded_v.end(), uint64_t(0));
		cumulative_tlen_rounded = std::accumulate(tlen_rounded_v.begin(), tlen_rounded_v.end(), uint64_t(0));

		std::vector<uint8_t> contiguous_qseq(cumulative_qlen_rounded, (uint64_t)0);
		std::vector<uint8_t> contiguous_tseq(cumulative_tlen_rounded, (uint64_t)0);

		uint64_t k = 0;
		for(int i = 0; i < num_align; i++){
			for(int j = 0; j < qlen_v[i]; j++){
				contiguous_qseq[k + j] = query_batch[i][j];
			}
			k += qlen_rounded_v[i];
		}

		k = 0;
		for(int i = 0; i < num_align; i++){
			for(int j = 0; j < tlen_v[i]; j++){
				contiguous_tseq[k + j] = target_batch[i][j];
			}
			k += tlen_rounded_v[i];
		}

		std::partial_sum(tlen_rounded_v.begin(), tlen_rounded_v.end() - 1, tlen_rounded_ps_v.begin() + 1);
		std::partial_sum(qlen_rounded_v.begin(), qlen_rounded_v.end() - 1, qlen_rounded_ps_v.begin() + 1);

		int w_new = w;
		for(int i = 0; i < num_align; i++){
			if (w < 0) w_new = tlen_v[i] > qlen_v[i]? tlen_v[i] : qlen_v[i];
			int n_col = qlen_v[i] < tlen_v[i]? qlen_v[i] : tlen_v[i];
			n_col = ((n_col < w_new + 1? n_col : w_new + 1) + 15) / 16 + 1; 
			p_rounded[i] = ((uint64_t)(qlen_v[i] + tlen_v[i] - 1) * n_col + 1) * 16;
			w_new = w;
		}

		cumulative_p_rounded = std::accumulate(p_rounded.begin(), p_rounded.end(), uint64_t(0));
		std::partial_sum(p_rounded.begin(), p_rounded.end() - 1, p_rounded_ps.begin() + 1);

		for(int i = 0; i < num_align; i++){
			off_v[i] = (qlen_v[i] + tlen_v[i] - 1);
		}
		cumulative_off = std::accumulate(off_v.begin(), off_v.end(), uint64_t(0));
		std::partial_sum(off_v.begin(), off_v.end() - 1, off_ps_v.begin() + 1);

		uint8_t *qseq_d, *tseq_d;
		int8_t *mat_d;
		ksw_extz_t *ez_d;
		int32_t *H_d; 
		uint8_t *p_d;
		int *off_d = 0, *off_r_d = 0;
		int8_t *u_d, *v_d, *x_d, *y_d, *s_d; 
		int *tlen_d, *qlen_d;
		uint64_t *tlen_ps_d, *qlen_ps_d, *p_ps_d, *off_ps_d;

		const auto start = std::chrono::high_resolution_clock::now();

		CHECK(hipDeviceReset());

		CHECK(hipMalloc((void**)&mat_d, 25 * sizeof(int8_t))); 		
		CHECK(hipMemcpy(mat_d, mat, 25 * sizeof(uint8_t), hipMemcpyHostToDevice));
		
		CHECK(hipMalloc((void**)&ez_d,      num_align * sizeof(ksw_extz_t)));
		CHECK(hipMalloc((void**)&tlen_d,    num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&qlen_d,    num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&tlen_ps_d, num_align * sizeof(uint64_t)));
		CHECK(hipMalloc((void**)&qlen_ps_d, num_align * sizeof(uint64_t)));
		CHECK(hipMalloc((void**)&p_ps_d, 	num_align * sizeof(uint64_t)));
		
		CHECK(hipMalloc((void**)&qseq_d,    cumulative_qlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&tseq_d,    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&u_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&v_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&y_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&s_d,       cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&p_d,       cumulative_p_rounded    * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&H_d,       cumulative_tlen_rounded * sizeof(int32_t)));
		if (!(flag&KSW_EZ_SCORE_ONLY)){
			CHECK(hipMalloc((void**)&off_ps_d, 				num_align      * sizeof(uint64_t)));
			CHECK(hipMalloc((void**)&off_d,   				cumulative_off * sizeof(int)));
			CHECK(hipMalloc((void**)&off_r_d, 				cumulative_off * sizeof(int)));
			CHECK(hipMemcpy(off_ps_d, 	off_ps_v.data(),	num_align      * sizeof(uint64_t), hipMemcpyHostToDevice));
		}

		CHECK(hipMemset(ez_d,   0,  num_align * sizeof(ksw_extz_t)));
		CHECK(hipMemset(s_d,    0,  cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMemset(p_d,    0,  cumulative_p_rounded * sizeof(uint8_t)));
		CHECK(hipMemset(qseq_d, 0,  cumulative_qlen_rounded * sizeof(uint8_t)));
		CHECK(hipMemset(tseq_d, 0,  cumulative_tlen_rounded * sizeof(uint8_t)));

		CHECK(hipMemcpy(qseq_d, 	contiguous_qseq.data(),  	cumulative_qlen_rounded * sizeof(uint8_t),  hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tseq_d, 	contiguous_tseq.data(), 	cumulative_tlen_rounded * sizeof(uint8_t),  hipMemcpyHostToDevice));
		CHECK(hipMemcpy(qlen_d, 	qlen_v.data(),          	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tlen_d, 	tlen_v.data(),          	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tlen_ps_d, 	tlen_rounded_ps_v.data(),	num_align * sizeof(uint64_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(qlen_ps_d, 	qlen_rounded_ps_v.data(),	num_align * sizeof(uint64_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(p_ps_d, 	p_rounded_ps.data(),		num_align * sizeof(uint64_t), 				hipMemcpyHostToDevice));

		CHECK(hipGetLastError());		

		const auto start_k = std::chrono::high_resolution_clock::now();

		ksw_extz2_gpu_multialign<<<num_align, 64>>>(u_d, v_d, x_d, y_d, s_d, p_d, H_d, off_d, off_r_d,
						qlen_d, qseq_d, tlen_d, tseq_d, m, mat_d, q, e, w, zdrop, 0, flag, ez_d, tlen_ps_d, qlen_ps_d, p_ps_d, off_ps_d);	

		CHECK(hipGetLastError());											
		CHECK(hipDeviceSynchronize());
		const auto end_k = std::chrono::high_resolution_clock::now();

		CHECK(hipMemcpy(ez_v.data(), ez_d, num_align * sizeof(ksw_extz_t), hipMemcpyDeviceToHost));

		const auto end = std::chrono::high_resolution_clock::now();
		
		std::chrono::duration<double> time_k = (end_k - start_k);
		// printf("%f\n", time_k.count());

		std::chrono::duration<double> time = (end - start);
		diff += time_k.count(); // time.count();

		// for(auto e : ez_v) 
		// 	std::cout << e.score << std::endl;

		CHECK(hipFree(qseq_d));
		CHECK(hipFree(tseq_d));
		CHECK(hipFree(mat_d));
		CHECK(hipFree(ez_d));
		CHECK(hipFree(u_d));
		CHECK(hipFree(v_d));
		CHECK(hipFree(x_d));
		CHECK(hipFree(y_d));
		CHECK(hipFree(s_d));
		CHECK(hipFree(p_d));
		CHECK(hipFree(H_d));
		CHECK(hipFree(tlen_ps_d));
		CHECK(hipFree(qlen_ps_d));
		CHECK(hipFree(p_ps_d));
		if (!(flag&KSW_EZ_SCORE_ONLY)) {
			CHECK(hipFree(off_d)); 
			CHECK(hipFree(off_r_d));
			CHECK(hipFree(off_ps_d));
		}

		target_batch.clear();
		query_batch.clear();

		*required = (25 * sizeof(int8_t));
		
		if(!last){
			std::string seq;
			seq.resize(qlen);
			for (int i = 0; i < qlen; i++) seq[i] = qseq[qlen - 1 - i];
			query_batch.push_back(seq);
		
			seq.resize(tlen);
			for (int i = 0; i < tlen; i++) seq[i] = tseq[i];
			target_batch.push_back(seq);
		
			seq.clear();
		
			*required += mem;
		}
	}
	else if (strcmp(algo, "extd2_gpu_multialign") == 0) {
#ifdef EXTD2_PRESET		
		// Default minimap2 settings
		int8_t a = 2, b = 4, q = 4, e = 2, q2 = 24, e2 = 1;
		int zdrop = 400;
		ksw_gen_simple_mat(5, mat, a, -b);
#endif
		int w_tmp = w;
		if (w < 0) w_tmp = tlen > qlen? tlen : qlen;
		int tlen_ = (tlen + 15) / 16;														// round to multiple of 16
		int n_col_ = qlen < tlen? qlen : tlen;
    	n_col_ = ((n_col_ < w_tmp + 1? n_col_ : w_tmp + 1) + 15) / 16 + 1;              			// round to multiple of 16
		int qlen_ = (qlen + 15) / 16;

		cells += (qlen*tlen);

		uint64_t mem = 0;
		mem += 1 * sizeof(ksw_extz_gpu_t); 																		// score
		mem += (tlen_ * 16) * sizeof(int32_t); 															// H
		mem += (qlen_ * 16) * sizeof(char); 																// qseq
		mem += (tlen_ * 16) * sizeof(char);																// tseq
		mem += (tlen_  * 16) * 6 * sizeof(uint8_t); 														// u, v, x, y, x2, y2
		mem += ((uint64_t)((qlen_ * 16) + (tlen_ * 16)) * n_col_ + 1) * 16 * sizeof(uint8_t);		// p
		mem += (4 * sizeof(uint32_t));																			// tlen ps, qlen ps, p ps, off ps
		mem += (4 * sizeof(int));																				// tlen, qlen
		if (!(flag&KSW_EZ_SCORE_ONLY)) mem += (qlen_ * 16 + tlen_ * 16 - 1) * 2 * sizeof(int); 		// off, off_end
		
		// std::cerr << avail << "\t" << *required << "\t" << mem << "\t" << query_batch.size() << std::endl;

		if(*required + mem < avail && !last){
			std::string seq;
			seq.resize(qlen);
			for (int i = 0; i < qlen; i++) seq[i] = qseq[qlen - 1 - i];
			query_batch.push_back(seq);
		
			seq.resize(tlen);
			for (int i = 0; i < tlen; i++) seq[i] = tseq[i];
			target_batch.push_back(seq);
		
			seq.clear();
		 	*required += mem;

		 	assert(*required>0);
		
			return;
		}

		// if(query_batch.size() < 1000) return;

		uint32_t num_align = query_batch.size();
		assert(query_batch.size() == target_batch.size());

		std::vector<ksw_extz_t> ez_v(num_align);
		std::vector<int>   		qlen_v(num_align, 0);
		std::vector<int>   		tlen_v(num_align, 0);
		std::vector<uint32_t>   qlen_rounded_v(num_align, 0);
		std::vector<uint32_t>   tlen_rounded_v(num_align, 0);
		std::vector<uint64_t>   p_rounded(num_align, (uint64_t)0);
		std::vector<uint32_t>   p_rounded_ps(num_align, (uint32_t)0);
		std::vector<uint32_t>   qlen_rounded_ps_v(num_align, (uint32_t)0);
		std::vector<uint32_t>   tlen_rounded_ps_v(num_align, (uint32_t)0);
		std::vector<uint32_t>   off_v(num_align, (uint64_t)0);
		std::vector<uint32_t>   off_ps_v(num_align, (uint32_t)0);

		ez_v.shrink_to_fit();
		qlen_v.shrink_to_fit();
		tlen_v.shrink_to_fit();
		qlen_rounded_v.shrink_to_fit();
		tlen_rounded_v.shrink_to_fit();
		p_rounded.shrink_to_fit();
		p_rounded_ps.shrink_to_fit();
		qlen_rounded_ps_v.shrink_to_fit();
		tlen_rounded_ps_v.shrink_to_fit();
		off_v.shrink_to_fit();
		off_ps_v.shrink_to_fit();

		uint64_t cumulative_qlen_rounded = 0;
		uint64_t cumulative_tlen_rounded = 0;
		uint64_t cumulative_p_rounded = 0;
		uint64_t cumulative_off = 0;
		
		std::transform(query_batch.begin(),  query_batch.end(),  qlen_v.begin(), [](std::string& str){return str.size();});
		std::transform(target_batch.begin(), target_batch.end(), tlen_v.begin(), [](std::string& str){return str.size();});
		std::transform(query_batch.begin(),  query_batch.end(),  qlen_rounded_v.begin(), [](std::string& str){return std::floor((str.size() + 15)/16) * 16;});
		std::transform(target_batch.begin(), target_batch.end(), tlen_rounded_v.begin(), [](std::string& str){return std::floor((str.size() + 15)/16) * 16;});
		
		cumulative_qlen_rounded = std::accumulate(qlen_rounded_v.begin(), qlen_rounded_v.end(), uint64_t(0));
		cumulative_tlen_rounded = std::accumulate(tlen_rounded_v.begin(), tlen_rounded_v.end(), uint64_t(0));

		std::vector<uint8_t> contiguous_qseq(cumulative_qlen_rounded, (uint64_t)0);
		std::vector<uint8_t> contiguous_tseq(cumulative_tlen_rounded, (uint64_t)0);

		uint64_t k = 0;
		for(int i = 0; i < num_align; i++){
			for(int j = 0; j < qlen_v[i]; j++){
				contiguous_qseq[k + j] = query_batch[i][j];
			}
			k += qlen_rounded_v[i];
		}

		k = 0;
		for(int i = 0; i < num_align; i++){
			for(int j = 0; j < tlen_v[i]; j++){
				contiguous_tseq[k + j] = target_batch[i][j];
			}
			k += tlen_rounded_v[i];
		}

		std::partial_sum(tlen_rounded_v.begin(), tlen_rounded_v.end() - 1, tlen_rounded_ps_v.begin() + 1);
		std::partial_sum(qlen_rounded_v.begin(), qlen_rounded_v.end() - 1, qlen_rounded_ps_v.begin() + 1);

		w_tmp = w;
		for(int i = 0; i < num_align; i++){
			if (w < 0) w_tmp = tlen_v[i] > qlen? tlen_v[i] : qlen_v[i];
			n_col_ = qlen_v[i] < tlen_v[i]? qlen_v[i] : tlen_v[i];
			n_col_ = ((n_col_ < w_tmp + 1? n_col_ : w_tmp + 1) + 15) / 16 + 1;              			// round to multiple of 16
			p_rounded[i] = ((uint64_t)(qlen_v[i] + tlen_v[i] - 1) * n_col_ + 1) * 16;
			w_tmp = w;
		}

		cumulative_p_rounded = std::accumulate(p_rounded.begin(), p_rounded.end(), uint64_t(0));
		
		std::partial_sum(p_rounded.begin(), p_rounded.end() - 1, p_rounded_ps.begin() + 1);

		for(int i = 0; i < num_align; i++){
			off_v[i] = (qlen_v[i] + tlen_v[i] - 1);
		}
		cumulative_off = std::accumulate(off_v.begin(), off_v.end(), uint64_t(0));
		std::partial_sum(off_v.begin(), off_v.end() - 1, off_ps_v.begin() + 1);

		uint8_t *qseq_d, *tseq_d;
		int8_t *mat_d;
		ksw_extz_t *ez_d;
		int32_t *H_d; 
		uint8_t *p_d;
		int *off_d = 0, *off_r_d = 0;
		int8_t *u_d, *v_d, *x_d, *y_d, *x2_d, *y2_d; //  *s_d; 
		int *tlen_d, *qlen_d;
		uint32_t *tlen_ps_d, *qlen_ps_d, *p_ps_d, *off_ps_d;

		// for(auto l : p_rounded_ps){
		// 	if(l < 0) std::cerr << l << " ";
		// }
		// std::cerr << std::endl;
		// 
		// std::cerr << cumulative_off << " " << cumulative_p_rounded << " " << cumulative_qlen_rounded << " " << cumulative_tlen_rounded << std::endl;

		int8_t min_sc, max_sc;
		for (int t = 1, max_sc = mat[0], min_sc = mat[1]; t < 25; ++t) { // set max_sc to maximum score in mat, and min_sc to minimum score in mat
			max_sc = max_sc > mat[t]? max_sc : mat[t];
			min_sc = min_sc < mat[t]? min_sc : mat[t];
		}

		CHECK(hipMalloc((void**)&mat_d, 25 * sizeof(int8_t))); 		
		CHECK(hipMemcpy(mat_d, mat, 25 * sizeof(uint8_t), hipMemcpyHostToDevice));

		std::cerr << num_align << " " << *required << " " << cumulative_off << " " << cumulative_p_rounded << " " << cumulative_qlen_rounded << " " << cumulative_tlen_rounded << std::endl;

		int tmp;
		if (q2 + e2 < q + e) tmp = q, q = q2, q2 = tmp, tmp = e, e = e2, e2 = tmp; // make sure q+e no larger than q2+e2

		CHECK(hipMalloc((void**)&ez_d,      num_align * sizeof(ksw_extz_t)));
		CHECK(hipMalloc((void**)&tlen_d,    num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&qlen_d,    num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&tlen_ps_d, num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&qlen_ps_d, num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&p_ps_d, 	num_align * sizeof(uint32_t)));
		
		CHECK(hipMalloc((void**)&qseq_d,    cumulative_qlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&tseq_d,    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&u_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&v_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&y_d,	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x2_d, 	    cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&y2_d, 	    cumulative_tlen_rounded * sizeof(uint8_t)));
		// CHECK(hipMalloc((void**)&s_d,       cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&p_d,       cumulative_p_rounded    * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&H_d,       cumulative_tlen_rounded * sizeof(int32_t)));
		if (!(flag&KSW_EZ_SCORE_ONLY)){
			CHECK(hipMalloc((void**)&off_ps_d, 				num_align      * sizeof(uint32_t)));
			CHECK(hipMalloc((void**)&off_d,   				cumulative_off * sizeof(int)));
			CHECK(hipMalloc((void**)&off_r_d, 				cumulative_off * sizeof(int)));
			CHECK(hipMemcpy(off_ps_d, 	off_ps_v.data(),	num_align      * sizeof(uint32_t), hipMemcpyHostToDevice));
		}

		
		// auto start = std::chrono::high_resolution_clock::now();

		// CHECK(hipMemset(ez_d,   0,  num_align * sizeof(ksw_extz_t)));
		// CHECK(hipMemset(s_d,    0,  cumulative_tlen_rounded * sizeof(uint8_t)));
		// CHECK(hipMemset(p_d,    0,  cumulative_p_rounded * sizeof(uint8_t)));
		// CHECK(hipMemset(qseq_d, 0,  cumulative_qlen_rounded * sizeof(uint8_t)));
		// CHECK(hipMemset(tseq_d, 0,  cumulative_tlen_rounded * sizeof(uint8_t)));

		CHECK(hipMemcpy(qseq_d, 	contiguous_qseq.data(),  	cumulative_qlen_rounded * sizeof(uint8_t),  hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tseq_d, 	contiguous_tseq.data(), 	cumulative_tlen_rounded * sizeof(uint8_t),  hipMemcpyHostToDevice));
		CHECK(hipMemcpy(qlen_d, 	qlen_v.data(),          	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tlen_d, 	tlen_v.data(),          	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tlen_ps_d, 	tlen_rounded_ps_v.data(),	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(qlen_ps_d, 	qlen_rounded_ps_v.data(),	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(p_ps_d, 	p_rounded_ps.data(),		num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));

		

		CHECK(hipGetLastError());		

		auto start_k = std::chrono::high_resolution_clock::now();
	
		// ksw_extd2_gpu_multialign<<<num_align, 64>>>(u_d, v_d, x_d, y_d, x2_d, y2_d, /*s_d,*/ p_d, H_d, off_d, off_r_d, qlen_d, qseq_d, tlen_d, tseq_d, m, 
		// 	mat_d, q, e, q2, e2, w, zdrop, 0, flag, ez_d, tlen_ps_d, qlen_ps_d, p_ps_d, off_ps_d);	

		// for(int iter = 0; iter < 3; iter++){
		 	ksw_extd2_gpu_multialign<<<num_align, BLOCK_DIM>>>(u_d, v_d, x_d, y_d, x2_d, y2_d, /* s_d, */ p_d, H_d, off_d, off_r_d, qlen_d, qseq_d, tlen_d, tseq_d, /*m,*/
		 		mat_d, q, e, q2, e2, w, zdrop, 0, flag, ez_d, tlen_ps_d, qlen_ps_d, p_ps_d, off_ps_d, min_sc);
		// }

		/* 
		hipDeviceSynchronize();
		
		auto start = std::chrono::high_resolution_clock::now();
		ksw_extd2_gpu_multialign<<<64, 64>>>(u_d, v_d, x_d, y_d, x2_d, y2_d, p_d, H_d, off_d, off_r_d, qlen_d, qseq_d, tlen_d, tseq_d, m, 
			mat_d, q, e, q2, e2, w, zdrop, 0, flag, ez_d, tlen_ps_d, qlen_ps_d, p_ps_d, off_ps_d);
		CHECK(hipDeviceSynchronize());
		auto end = std::chrono::high_resolution_clock::now();
		std::chrono::duration<double> time = (end - start);
		uint64_t tot_cells = 0;
		for (int i = 0; i < 64; i++){
			tot_cells += (qlen_v[i] * tlen_v[i]);
		}
		std::cerr << "64 blocks: " << time.count() << " s, GCUPS: " << (float)tot_cells/time.count()*pow(10, -9) << std::endl;

		start = std::chrono::high_resolution_clock::now();
		ksw_extd2_gpu_multialign<<<128, 64>>>(u_d, v_d, x_d, y_d, x2_d, y2_d, p_d, H_d, off_d, off_r_d, qlen_d, qseq_d, tlen_d, tseq_d, m, 
			mat_d, q, e, q2, e2, w, zdrop, 0, flag, ez_d, tlen_ps_d, qlen_ps_d, p_ps_d, off_ps_d);
		CHECK(hipDeviceSynchronize());
		end = std::chrono::high_resolution_clock::now();
		time = (end - start);
		tot_cells = 0;
		for (int i = 0; i < 128; i++){
			tot_cells += (qlen_v[i] * tlen_v[i]);
		}
		std::cerr << "128 blocks: " << time.count() << " s, GCUPS: " << (float)tot_cells/time.count()*pow(10, -9) << std::endl;

		start = std::chrono::high_resolution_clock::now();
		ksw_extd2_gpu_multialign<<<256, 64>>>(u_d, v_d, x_d, y_d, x2_d, y2_d, p_d, H_d, off_d, off_r_d, qlen_d, qseq_d, tlen_d, tseq_d, m, 
			mat_d, q, e, q2, e2, w, zdrop, 0, flag, ez_d, tlen_ps_d, qlen_ps_d, p_ps_d, off_ps_d);
		CHECK(hipDeviceSynchronize());
		end = std::chrono::high_resolution_clock::now();
		time = (end - start);
		tot_cells = 0;
		for (int i = 0; i < 256; i++){
			tot_cells += (qlen_v[i] * tlen_v[i]);
		}
		std::cerr << "256 blocks: " << time.count() << " s, GCUPS: " << (float)tot_cells/time.count()*pow(10, -9) << std::endl;

		start = std::chrono::high_resolution_clock::now();
		ksw_extd2_gpu_multialign<<<512, 64>>>(u_d, v_d, x_d, y_d, x2_d, y2_d, p_d, H_d, off_d, off_r_d, qlen_d, qseq_d, tlen_d, tseq_d, m, 
			mat_d, q, e, q2, e2, w, zdrop, 0, flag, ez_d, tlen_ps_d, qlen_ps_d, p_ps_d, off_ps_d);
		CHECK(hipDeviceSynchronize());
		end = std::chrono::high_resolution_clock::now();
		time = (end - start);
		tot_cells = 0;
		for (int i = 0; i < 512; i++){
			tot_cells += (qlen_v[i] * tlen_v[i]);
		}
		std::cerr << "512 blocks: " << time.count() << " s, GCUPS: " << (float)tot_cells/time.count()*pow(10, -9) << std::endl;

		start = std::chrono::high_resolution_clock::now();
		ksw_extd2_gpu_multialign<<<1024, 64>>>(u_d, v_d, x_d, y_d, x2_d, y2_d, p_d, H_d, off_d, off_r_d, qlen_d, qseq_d, tlen_d, tseq_d, m, 
			mat_d, q, e, q2, e2, w, zdrop, 0, flag, ez_d, tlen_ps_d, qlen_ps_d, p_ps_d, off_ps_d);
		CHECK(hipDeviceSynchronize());
		end = std::chrono::high_resolution_clock::now();
		time = (end - start);
		tot_cells = 0;
		for (int i = 0; i < 1024; i++){
			tot_cells += (qlen_v[i] * tlen_v[i]);
		}
		std::cerr << "1024 blocks: " << time.count() << " s, GCUPS: " << (float)tot_cells/time.count()*pow(10, -9) << std::endl;

		start = std::chrono::high_resolution_clock::now();
		ksw_extd2_gpu_multialign<<<num_align, 64>>>(u_d, v_d, x_d, y_d, x2_d, y2_d, p_d, H_d, off_d, off_r_d, qlen_d, qseq_d, tlen_d, tseq_d, m, 
			mat_d, q, e, q2, e2, w, zdrop, 0, flag, ez_d, tlen_ps_d, qlen_ps_d, p_ps_d, off_ps_d);
		CHECK(hipDeviceSynchronize());
		end = std::chrono::high_resolution_clock::now();
		time = (end - start);
		tot_cells = 0;
		for (int i = 0; i < num_align; i++){
			tot_cells += (qlen_v[i] * tlen_v[i]);
		}
		std::cerr << "1060 blocks: " << time.count() << " s, GCUPS: " << (float)tot_cells/time.count()*pow(10, -9) << std::endl;
		
		*/

		CHECK(hipGetLastError());											
		CHECK(hipDeviceSynchronize());

		const auto end_k = std::chrono::high_resolution_clock::now();
		std::chrono::duration<double> time_k = (end_k - start_k);


		CHECK(hipMemcpy(ez_v.data(), ez_d, num_align * sizeof(ksw_extz_t), hipMemcpyDeviceToHost));

		// const auto end2 = std::chrono::high_resolution_clock::now();
		// std::chrono::duration<double> time_k = (end_k - start_k);
		// printf("%f\n", time_k.count());

		// std::chrono::duration<double> time = (end - start);
		diff += time_k.count(); // time.count();

		for(auto e : ez_v) 
			std::cout << e.score << std::endl;

		CHECK(hipFree(qseq_d));
		CHECK(hipFree(tseq_d));
		CHECK(hipFree(ez_d));
		CHECK(hipFree(u_d));
		CHECK(hipFree(v_d));
		CHECK(hipFree(x_d));
		CHECK(hipFree(y_d));
		CHECK(hipFree(x2_d));
		CHECK(hipFree(y2_d));
		// CHECK(hipFree(s_d));
		CHECK(hipFree(p_d));
		CHECK(hipFree(H_d));
		CHECK(hipFree(tlen_ps_d));
		CHECK(hipFree(qlen_ps_d));
		CHECK(hipFree(p_ps_d));
		if (!(flag&KSW_EZ_SCORE_ONLY)) {
			CHECK(hipFree(off_d)); 
			CHECK(hipFree(off_r_d));
			CHECK(hipFree(off_ps_d));
		}

		target_batch.clear();
		query_batch.clear();


		CHECK(hipFree(mat_d));
		
		*required = (25 * sizeof(int8_t));

		
		if(!last){
			std::string seq;
			seq.resize(qlen);
			for (int i = 0; i < qlen; i++) seq[i] = qseq[qlen - 1 - i];
			query_batch.push_back(seq);
		
			seq.resize(tlen);
			for (int i = 0; i < tlen; i++) seq[i] = tseq[i];
			target_batch.push_back(seq);
		
			seq.clear();
		
			*required += mem;
		}
		
	}
	else if (strcmp(algo, "exts2_gpu_multialign") == 0) {
#ifdef SPLICE_PRESET
		// Default minimap2 settings for spliced alignment 
		int8_t a = 2, b = 4, q = 4, e = 2, q2 = 24, noncan = 0;
		int w = 5, flag = 0, zdrop = 400, junc_pen = 0, junc_bonus = 0; // e2 = 9;
#else   // ksw2 default settings
		int8_t junc_bonus = 0, a = 1, b = 2, noncan = 4;
		q = 2, e = 1, q2 = 32;
#endif
		ksw_gen_simple_mat(5, mat, a, b);

		int w_tmp = w;
		if (w < 0) w_tmp = tlen > qlen? tlen : qlen;
		int tlen_ = (tlen + 15) / 16;														// round to multiple of 16
		int n_col_ = qlen < tlen? qlen : tlen;
    	n_col_ = ((n_col_ < w_tmp + 1? n_col_ : w_tmp + 1) + 15) / 16 + 1;              			// round to multiple of 16
		int qlen_ = (qlen + 15) / 16;

		cells += (qlen*tlen);

		uint64_t mem = 0;
		mem += 1 * sizeof(ksw_extz_gpu_t); 																		// score
		mem += ((tlen_ + 1) * 16) * sizeof(int32_t); 															// H
		mem += ((qlen_ + 1) * 16) * sizeof(char); 																// qseq
		mem += ((tlen_ + 1) * 16) * sizeof(char);																// tseq
		mem += ((tlen_ + 1) * 16) * 7 * sizeof(uint8_t); 														// u, v, x, y, x2, y2, s
		mem += ((uint64_t)(((qlen_ + 1) * 16) + ((tlen_ + 1) * 16)) * n_col_ + 1) * 16 * sizeof(uint8_t);		// p
		mem += (4 * sizeof(uint64_t));																			// tlen ps, qlen ps, p ps, off ps
		mem += (4 * sizeof(int));																				// tlen, qlen
		if (!(flag&KSW_EZ_SCORE_ONLY)) mem += ((qlen_ + 1) * 16 + (tlen_ + 1) * 16 - 1) * 2 * sizeof(int); 		// off, off_end
		
		// std::cerr << avail << "\t" << *required << "\t" << mem << "\t" << query_batch.size() << std::endl;

		if(*required + mem < avail && !last){
			std::string seq;
			seq.resize(qlen);
			for (int i = 0; i < qlen; i++) seq[i] = qseq[qlen - 1 - i];
			query_batch.push_back(seq);
		
			seq.resize(tlen);
			for (int i = 0; i < tlen; i++) seq[i] = tseq[i];
			target_batch.push_back(seq);
		
			seq.clear();
		 	*required += mem;

		 	assert(*required>0);
		
			return;
		}

		uint32_t num_align = query_batch.size();
		assert(query_batch.size() == target_batch.size());

		std::vector<ksw_extz_t> ez_v(num_align);
		std::vector<int>   		qlen_v(num_align, 0);
		std::vector<int>   		tlen_v(num_align, 0);
		std::vector<uint32_t>   qlen_rounded_v(num_align, 0);
		std::vector<uint32_t>   tlen_rounded_v(num_align, 0);
		std::vector<uint64_t>   p_rounded(num_align, (uint64_t)0);
		std::vector<uint64_t>   p_rounded_ps(num_align, (uint64_t)0);
		std::vector<uint64_t>   qlen_rounded_ps_v(num_align, (uint64_t)0);
		std::vector<uint64_t>   tlen_rounded_ps_v(num_align, (uint64_t)0);
		std::vector<uint64_t>   off_v(num_align, (uint64_t)0);
		std::vector<uint64_t>   off_ps_v(num_align, (uint64_t)0);

		ez_v.shrink_to_fit();
		qlen_v.shrink_to_fit();
		tlen_v.shrink_to_fit();
		qlen_rounded_v.shrink_to_fit();
		tlen_rounded_v.shrink_to_fit();
		p_rounded.shrink_to_fit();
		p_rounded_ps.shrink_to_fit();
		qlen_rounded_ps_v.shrink_to_fit();
		tlen_rounded_ps_v.shrink_to_fit();
		off_v.shrink_to_fit();
		off_ps_v.shrink_to_fit();

		uint64_t cumulative_qlen_rounded = 0;
		uint64_t cumulative_tlen_rounded = 0;
		uint64_t cumulative_p_rounded = 0;
		uint64_t cumulative_off = 0;
		
		std::transform(query_batch.begin(),  query_batch.end(),  qlen_v.begin(), [](std::string& str){return str.size();});
		std::transform(target_batch.begin(), target_batch.end(), tlen_v.begin(), [](std::string& str){return str.size();});
		std::transform(query_batch.begin(),  query_batch.end(),  qlen_rounded_v.begin(), [](std::string& str){return std::floor((str.size() + 15)/16 + 1) * 16;});
		std::transform(target_batch.begin(), target_batch.end(), tlen_rounded_v.begin(), [](std::string& str){return std::floor((str.size() + 15)/16 + 1) * 16;});
		
		cumulative_qlen_rounded = std::accumulate(qlen_rounded_v.begin(), qlen_rounded_v.end(), uint64_t(0));
		cumulative_tlen_rounded = std::accumulate(tlen_rounded_v.begin(), tlen_rounded_v.end(), uint64_t(0));

		std::vector<uint8_t> contiguous_qseq(cumulative_qlen_rounded, (uint64_t)0);
		std::vector<uint8_t> contiguous_tseq(cumulative_tlen_rounded, (uint64_t)0);

		uint64_t k = 0;
		for(int i = 0; i < num_align; i++){
			for(int j = 0; j < qlen_v[i]; j++){
				contiguous_qseq[k + j] = query_batch[i][j];
			}
			k += qlen_rounded_v[i];
		}

		k = 0;
		for(int i = 0; i < num_align; i++){
			for(int j = 0; j < tlen_v[i]; j++){
				contiguous_tseq[k + j] = target_batch[i][j];
			}
			k += tlen_rounded_v[i];
		}

		std::partial_sum(tlen_rounded_v.begin(), tlen_rounded_v.end() - 1, tlen_rounded_ps_v.begin() + 1);
		std::partial_sum(qlen_rounded_v.begin(), qlen_rounded_v.end() - 1, qlen_rounded_ps_v.begin() + 1);

		w_tmp = w;
		for(int i = 0; i < num_align; i++){
			if (w < 0) w_tmp = tlen_v[i] > qlen? tlen_v[i] : qlen_v[i];
			n_col_ = qlen_v[i] < tlen_v[i]? qlen_v[i] : tlen_v[i];
			n_col_ = ((n_col_ < w_tmp + 1? n_col_ : w_tmp + 1) + 15) / 16 + 1;              			// round to multiple of 16
			p_rounded[i] = ((uint64_t)(qlen_v[i] + tlen_v[i] - 1) * n_col_ + 1) * 16;
			w_tmp = w;
		}

		cumulative_p_rounded = std::accumulate(p_rounded.begin(), p_rounded.end(), uint64_t(0));
		
		std::partial_sum(p_rounded.begin(), p_rounded.end() - 1, p_rounded_ps.begin() + 1);

		for(int i = 0; i < num_align; i++){
			off_v[i] = (qlen_v[i] + tlen_v[i] - 1);
		}
		cumulative_off = std::accumulate(off_v.begin(), off_v.end(), uint64_t(0));
		std::partial_sum(off_v.begin(), off_v.end() - 1, off_ps_v.begin() + 1);

		uint8_t *qseq_d, *tseq_d;
		int8_t *mat_d;
		ksw_extz_t *ez_d;
		int32_t *H_d; 
		uint8_t *p_d;
		int *off_d = 0, *off_r_d = 0;
		int8_t *u_d, *v_d, *x_d, *y_d, *x2_d, *s_d, *acceptor_d, *donor_d; 
		int *tlen_d, *qlen_d;
		uint64_t *tlen_ps_d, *qlen_ps_d, *p_ps_d, *off_ps_d;

		// for(auto l : p_rounded_ps){
		// 	if(l < 0) std::cerr << l << " ";
		// }
		// std::cerr << std::endl;
		// 
		// std::cerr << cumulative_off << " " << cumulative_p_rounded << " " << cumulative_qlen_rounded << " " << cumulative_tlen_rounded << std::endl;

		CHECK(hipMalloc((void**)&mat_d, 25 * sizeof(int8_t))); 		
		CHECK(hipMemcpy(mat_d, mat, 25 * sizeof(uint8_t), hipMemcpyHostToDevice));

		// std::cerr << num_align << " " << *required << " " << cumulative_off << " " << cumulative_p_rounded << " " << cumulative_qlen_rounded << " " << cumulative_tlen_rounded << std::endl;

		CHECK(hipMalloc((void**)&ez_d,      num_align * sizeof(ksw_extz_t)));
		CHECK(hipMalloc((void**)&tlen_d,    num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&qlen_d,    num_align * sizeof(uint32_t)));
		CHECK(hipMalloc((void**)&tlen_ps_d, num_align * sizeof(uint64_t)));
		CHECK(hipMalloc((void**)&qlen_ps_d, num_align * sizeof(uint64_t)));
		CHECK(hipMalloc((void**)&p_ps_d, 	num_align * sizeof(uint64_t)));
		
		CHECK(hipMalloc((void**)&qseq_d,    	cumulative_qlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&tseq_d,    	cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&u_d,	    	cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&v_d,	    	cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x_d,	    	cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&y_d,	    	cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x2_d, 	    	cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&s_d,       	cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&acceptor_d, 	cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&donor_d,		cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&p_d,       	cumulative_p_rounded    * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&H_d,       	cumulative_tlen_rounded * sizeof(int32_t)));
		if (!(flag&KSW_EZ_SCORE_ONLY)){
			CHECK(hipMalloc((void**)&off_ps_d, 				num_align      * sizeof(uint64_t)));
			CHECK(hipMalloc((void**)&off_d,   				cumulative_off * sizeof(int)));
			CHECK(hipMalloc((void**)&off_r_d, 				cumulative_off * sizeof(int)));
			CHECK(hipMemcpy(off_ps_d, 	off_ps_v.data(),	num_align      * sizeof(uint64_t), hipMemcpyHostToDevice));
		}

		const auto start_k = std::chrono::high_resolution_clock::now();

		CHECK(hipMemset(ez_d,   0,  num_align * sizeof(ksw_extz_t)));
		CHECK(hipMemset(s_d,    0,  cumulative_tlen_rounded * sizeof(uint8_t)));
		CHECK(hipMemset(p_d,    0,  cumulative_p_rounded * sizeof(uint8_t)));
		CHECK(hipMemset(qseq_d, 0,  cumulative_qlen_rounded * sizeof(uint8_t)));
		CHECK(hipMemset(tseq_d, 0,  cumulative_tlen_rounded * sizeof(uint8_t)));

		const auto start = std::chrono::high_resolution_clock::now();

		CHECK(hipMemcpy(qseq_d, 	contiguous_qseq.data(),  	cumulative_qlen_rounded * sizeof(uint8_t),  hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tseq_d, 	contiguous_tseq.data(), 	cumulative_tlen_rounded * sizeof(uint8_t),  hipMemcpyHostToDevice));
		CHECK(hipMemcpy(qlen_d, 	qlen_v.data(),          	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tlen_d, 	tlen_v.data(),          	num_align * sizeof(uint32_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tlen_ps_d, 	tlen_rounded_ps_v.data(),	num_align * sizeof(uint64_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(qlen_ps_d, 	qlen_rounded_ps_v.data(),	num_align * sizeof(uint64_t), 				hipMemcpyHostToDevice));
		CHECK(hipMemcpy(p_ps_d, 	p_rounded_ps.data(),		num_align * sizeof(uint64_t), 				hipMemcpyHostToDevice));

		CHECK(hipGetLastError());		

		ksw_exts2_gpu_multialign<<<num_align, 64>>>(u_d, v_d, x_d, y_d, x2_d, s_d, p_d, H_d, off_d, off_r_d, acceptor_d, donor_d,
			qlen_d, qseq_d, tlen_d, tseq_d, m, mat_d, q, e, q2, noncan, zdrop, junc_bonus, junc_pen, flag|KSW_EZ_SPLICE_FOR|KSW_EZ_REV_CIGAR, 0, ez_d,
			tlen_ps_d, qlen_ps_d, p_ps_d, off_ps_d);
		
		CHECK(hipGetLastError());											
		CHECK(hipDeviceSynchronize());
		const auto end = std::chrono::high_resolution_clock::now();
		const auto end_k = std::chrono::high_resolution_clock::now();

		CHECK(hipMemcpy(ez_v.data(), ez_d, num_align * sizeof(ksw_extz_t), hipMemcpyDeviceToHost));
		
		std::chrono::duration<double> time_k = (end_k - start_k);
		// printf("%f\n", time_k.count());

		std::chrono::duration<double> time = (end - start);
		diff += time_k.count(); // time.count();

		for(auto e : ez_v) 
			std::cout << e.score << std::endl;

		CHECK(hipFree(qseq_d));
		CHECK(hipFree(tseq_d));
		CHECK(hipFree(ez_d));
		CHECK(hipFree(u_d));
		CHECK(hipFree(v_d));
		CHECK(hipFree(x_d));
		CHECK(hipFree(y_d));
		CHECK(hipFree(x2_d));
		CHECK(hipFree(acceptor_d));
		CHECK(hipFree(donor_d));
		CHECK(hipFree(s_d));
		CHECK(hipFree(p_d));
		CHECK(hipFree(H_d));
		CHECK(hipFree(tlen_ps_d));
		CHECK(hipFree(qlen_ps_d));
		CHECK(hipFree(p_ps_d));
		if (!(flag&KSW_EZ_SCORE_ONLY)) {
			CHECK(hipFree(off_d)); 
			CHECK(hipFree(off_r_d));
			CHECK(hipFree(off_ps_d));
		}

		target_batch.clear();
		query_batch.clear();


		CHECK(hipFree(mat_d));
		
		*required = (25 * sizeof(int8_t));

		
		if(!last){
			std::string seq;
			seq.resize(qlen);
			for (int i = 0; i < qlen; i++) seq[i] = qseq[qlen - 1 - i];
			query_batch.push_back(seq);
		
			seq.resize(tlen);
			for (int i = 0; i < tlen; i++) seq[i] = tseq[i];
			target_batch.push_back(seq);
		
			seq.clear();
		
			*required += mem;
		}
		

	}
	else if (strcmp(algo, "extz2_gpu") == 0) {
#ifdef EXTZ2_PRESET
		q = 4, e = 2, zdrop = 400;
#endif
		uint8_t *qseq_d, *tseq_d;
		int8_t *mat_d;
		ksw_extz_t *ez_d;
		int32_t* H;
		int *off_d, *off_r_d = 0;
		int8_t *p;
		int8_t* u; 
		int8_t* v; 
		int8_t* x; 
		int8_t* y; 
		int8_t* s; 

		std::vector<char> rev_qseq(qlen);
		for (int i = 0; i < qlen; i++) rev_qseq[i] = qseq[qlen - 1 - i];
		rev_qseq.shrink_to_fit();
			
		if (w < 0) w = tlen > qlen? tlen : qlen;
		int tlen_ = (tlen + 15) / 16;														// round to multiple of 16
		int n_col_ = qlen < tlen? qlen : tlen;
    	n_col_ = ((n_col_ < w + 1? n_col_ : w + 1) + 15) / 16 + 1;              		// round to multiple of 16
		int qlen_ = (qlen + 15) / 16;

		CHECK(hipMalloc((void**)&qseq_d, qlen_*16*sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&tseq_d, tlen_*16*sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&mat_d, 25*sizeof(int8_t)));
		CHECK(hipMalloc((void**)&ez_d, sizeof(ksw_extz_t)));
			
		// alignment data structures needed in the kernel
		CHECK(hipMalloc((void**)&u, (tlen_ + 1) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&v, (tlen_ + 1) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x, (tlen_ + 1) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&y, (tlen_ + 1) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&s, (tlen_ + qlen_ + 1) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&p, (((size_t)(qlen + tlen - 1)) * (n_col_) + 1) * 16 * sizeof(int8_t)));
		CHECK(hipMalloc((void**)&H, tlen * 16));
		if (!(flag&KSW_EZ_SCORE_ONLY)) CHECK(hipMalloc((void**)&off_d, (qlen + tlen - 1) * sizeof(int) * 2 ));
		if (!(flag&KSW_EZ_SCORE_ONLY)) CHECK(hipMalloc((void**)&off_r_d, (qlen + tlen - 1) * sizeof(int)));

		CHECK(hipMemset(ez_d, 0, sizeof(ksw_extz_gpu_t)));
		
		CHECK(hipMemset(s, 0, tlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMemset(qseq_d, 0, qlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMemset(tseq_d, 0, tlen_ * 16 * sizeof(uint8_t)));

		const auto start = std::chrono::high_resolution_clock::now();
			
		CHECK(hipMemcpy(qseq_d, rev_qseq.data(), qlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tseq_d, tseq, tlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(mat_d, mat, 25*sizeof(uint8_t), hipMemcpyHostToDevice));

		ksw_extz2_gpu<<<1, 64>>>(// km, 
			u, v, x, y, s, p, H, off_d, off_r_d,
			qlen, qseq_d, tlen, tseq_d, m, mat_d, q, e, w, zdrop, 0, flag, ez_d);
		
		CHECK(hipDeviceSynchronize());

		CHECK(hipMemcpy(ez, ez_d, sizeof(ksw_extz_t), hipMemcpyDeviceToHost));

		const auto end = std::chrono::high_resolution_clock::now();
		int8_t *p_host;
		p_host = (int8_t*)malloc((((size_t)(qlen + tlen - 1)) * n_col_ + 1) *16* sizeof(int8_t));
		CHECK(hipMemcpy(p_host, p, (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t), hipMemcpyDeviceToHost));

		int *off = nullptr, *off_end = nullptr;
		if (!(flag & KSW_EZ_SCORE_ONLY)) {
			off = (int*)malloc((qlen + tlen - 1) * sizeof(int));
			off_end = (int*)malloc((qlen + tlen - 1) * sizeof(int));
			CHECK(hipMemcpy(off, off_d, (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));
			CHECK(hipMemcpy(off_end, off_r_d, (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));
		}
		
		int end_bonus = 0;
		int rev_cigar = !!(flag & KSW_EZ_REV_CIGAR);
		if (!ez->zdropped && !(flag&KSW_EZ_EXTZ_ONLY)) {
			ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_*16, tlen-1, qlen-1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
			printf("CIGAR string: ");  
			for (int i = 0; i < ez->n_cigar; ++i) {  
				printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);  
			}  
			printf("\n"); 
		} else if (!ez->zdropped && (flag&KSW_EZ_EXTZ_ONLY) && ez->mqe + end_bonus > (int)ez->max) {
			ez->reach_end = 1;
			ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_*16, ez->mqe_t, qlen-1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
			printf("CIGAR string: ");  
			for (int i = 0; i < ez->n_cigar; ++i) {  
				printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);  
			}  
			printf("\n"); 
		} else if (ez->max_t >= 0 && ez->max_q >= 0) {
			ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_*16, ez->max_t, ez->max_q, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
			printf("CIGAR string: ");  
			for (int i = 0; i < ez->n_cigar; ++i) {  
				printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);  
			}  
			printf("\n"); 
		}
		if (off) free(off);
		if (off_end) free(off_end);
		
		free(p_host);
		printf("This score is from extz2_gpu: %d\n", ez->score);
		std::chrono::duration<double> time = (end - start);
		diff += time.count();

		// printf("%d\n", ez->score);

		CHECK(hipFree(qseq_d));
		CHECK(hipFree(tseq_d));
		CHECK(hipFree(mat_d));
		CHECK(hipFree(ez_d));
		CHECK(hipFree(u));
		CHECK(hipFree(v));
		CHECK(hipFree(x));
		CHECK(hipFree(y));
		CHECK(hipFree(s));
		CHECK(hipFree(p));
		CHECK(hipFree(H));
		if (!(flag&KSW_EZ_SCORE_ONLY)) CHECK(hipFree(off_d));
		if (!(flag&KSW_EZ_SCORE_ONLY)) CHECK(hipFree(off_r_d));

		rev_qseq.clear();
	}
	else if (strcmp(algo, "extd2_gpu") == 0) {
#ifdef EXTD2_PRESET		
		// Default minimap2 settings
		int8_t a = 2, b = 4, q = 4, e = 2, q2 = 24, e2 = 1;
		int zdrop = 400;
		ksw_gen_simple_mat(5, mat, a, -b);
#endif

		std::vector<char> rev_qseq(qlen);
		for (int i = 0; i < qlen; i++) rev_qseq[i] = qseq[qlen - 1 - i];
		rev_qseq.shrink_to_fit();

		uint8_t *qseq_d, *tseq_d;
		int8_t *mat_d;
		ksw_extz_t *ez_d;
		int32_t* H; 
		int8_t *p;
		int *off_d, *off_r_d = 0;
		int8_t* u; 
		int8_t* v; 
		int8_t* x; 
		int8_t* y; 
		int8_t* x2; 
		int8_t* y2; 
		int8_t* s; 

		if (w < 0) w = tlen > qlen? tlen : qlen;
		int tlen_ = (tlen + 15) / 16;														// round to multiple of 16
		int n_col_ = qlen < tlen? qlen : tlen;
    	n_col_ = ((n_col_ < w + 1? n_col_ : w + 1) + 15) / 16 + 1;              			// round to multiple of 16
		int qlen_ = (qlen + 15) / 16;

		const auto start = std::chrono::high_resolution_clock::now();

		CHECK(hipMalloc((void**)&qseq_d, qlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&tseq_d, tlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&mat_d, 25 * sizeof(int8_t)));
		CHECK(hipMalloc((void**)&ez_d, sizeof(ksw_extz_t)));
		CHECK(hipMalloc((void**)&u, (tlen_) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&v, (tlen_) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x, (tlen_) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&y, (tlen_) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x2, (tlen_) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&y2, (tlen_) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&s, (tlen_) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&p, (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t)));
		CHECK(hipMalloc((void**)&H, (tlen_) * 16 * sizeof(int32_t)));
		if (!(flag&KSW_EZ_SCORE_ONLY)){
			CHECK(hipMalloc((void**)&off_d, (qlen + tlen - 1) * sizeof(int)));
			CHECK(hipMalloc((void**)&off_r_d, (qlen + tlen - 1) * sizeof(int)));
		}

		CHECK(hipMemset(ez_d, 0, sizeof(ksw_extz_t)));
		
		CHECK(hipMemset(s, 0, tlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMemset(qseq_d, 0, qlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMemset(tseq_d, 0, tlen_ * 16 * sizeof(uint8_t)));

		CHECK(hipMemcpy(qseq_d, rev_qseq.data(), qlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tseq_d, tseq, tlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(mat_d, mat, 25*sizeof(uint8_t), hipMemcpyHostToDevice));

		CHECK(hipGetLastError());		

		const auto start_k = std::chrono::high_resolution_clock::now();

		ksw_extd2_gpu<<<1, 64>>>(u, v, x, y, x2, y2, s, p, H, off_d, off_r_d, qlen, qseq_d, tlen, tseq_d, m, mat_d, q, e, q2, e2, w, zdrop, 0, flag, ez_d);	

		CHECK(hipGetLastError());											
		CHECK(hipDeviceSynchronize());
		const auto end_k = std::chrono::high_resolution_clock::now();

		CHECK(hipMemcpy(ez, ez_d, sizeof(ksw_extz_t), hipMemcpyDeviceToHost));

		const auto end = std::chrono::high_resolution_clock::now();
		int8_t *p_host;
		p_host = (int8_t*)malloc((((size_t)(qlen + tlen - 1)) * n_col_ + 1) *16* sizeof(int8_t));
		CHECK(hipMemcpy(p_host, p, (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t), hipMemcpyDeviceToHost));

		int *off = nullptr, *off_end = nullptr;
		if (!(flag & KSW_EZ_SCORE_ONLY)) {
			off = (int*)malloc((qlen + tlen - 1) * sizeof(int));
			off_end = (int*)malloc((qlen + tlen - 1) * sizeof(int));
			CHECK(hipMemcpy(off, off_d, (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));
			CHECK(hipMemcpy(off_end, off_r_d, (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));
		}
		
		int end_bonus = 0;
		int rev_cigar = !!(flag & KSW_EZ_REV_CIGAR);
		if (!ez->zdropped && !(flag&KSW_EZ_EXTZ_ONLY)) {
			ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_*16, tlen-1, qlen-1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
			printf("CIGAR string: ");  
			for (int i = 0; i < ez->n_cigar; ++i) {  
				printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);  
			}  
			printf("\n"); 
		} else if (!ez->zdropped && (flag&KSW_EZ_EXTZ_ONLY) && ez->mqe + end_bonus > (int)ez->max) {
			ez->reach_end = 1;
			ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_*16, ez->mqe_t, qlen-1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
			printf("CIGAR string: ");  
			for (int i = 0; i < ez->n_cigar; ++i) {  
				printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);  
			}  
			printf("\n"); 
		} else if (ez->max_t >= 0 && ez->max_q >= 0) {
			ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_*16, ez->max_t, ez->max_q, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
			printf("CIGAR string: ");  
			for (int i = 0; i < ez->n_cigar; ++i) {  
				printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);  
			}  
			printf("\n"); 
		}
		
		if (off) free(off);
		if (off_end) free(off_end);

		std::chrono::duration<double> time_k = (end_k - start_k);
		// printf("%f\n", time_k.count());

		std::chrono::duration<double> time = (end - start);
		diff += time.count();

		printf("This score is from extd2_gpu: %d\n", ez->score);
		free(p_host);
		CHECK(hipFree(qseq_d));
		CHECK(hipFree(tseq_d));
		CHECK(hipFree(mat_d));
		CHECK(hipFree(ez_d));
		CHECK(hipFree(u));
		CHECK(hipFree(v));
		CHECK(hipFree(x));
		CHECK(hipFree(y));
		CHECK(hipFree(x2));
		CHECK(hipFree(y2));
		CHECK(hipFree(s));
		CHECK(hipFree(p));
		CHECK(hipFree(H));
		if (!(flag&KSW_EZ_SCORE_ONLY)) CHECK(hipFree(off_d));
		if (!(flag&KSW_EZ_SCORE_ONLY)) CHECK(hipFree(off_r_d));

		rev_qseq.clear();
		
	}
	else if (strcmp(algo, "exts2_gpu") == 0) {
#ifdef SPLICE_PRESET
		// Default minimap2 settings for spliced alignment 
		int8_t a = 2, b = 4, q = 4, e = 2, q2 = 24, noncan = 0;
		int w = 5, flag = 0, zdrop = 400, junc_pen = 0, junc_bonus = 0; // e2 = 9;
#else   // ksw2 default settings
		int8_t junc_bonus = 0, a = 1, b = 2, noncan = 4;
		q = 2, e = 1, q2 = 32;
#endif
		ksw_gen_simple_mat(5, mat, a, b);

		std::vector<char> rev_qseq(qlen);
		for (int i = 0; i < qlen; i++) rev_qseq[i] = qseq[qlen - 1 - i];
		rev_qseq.shrink_to_fit();

		uint8_t *qseq_d, *tseq_d;
		int8_t *mat_d;
		ksw_extz_t *ez_d;
		int32_t* H; 
		int8_t *p;
		int *off_d, *off_r_d = 0;
		int8_t* u; 
		int8_t* v; 
		int8_t* x; 
		int8_t* y; 
		int8_t* x2; 
		int8_t* s; 
		int8_t* donor; 
		int8_t* acceptor; 

		int tlen_ = (tlen + 15) / 16;								// round to multiple of 16
		int n_col_ = ((qlen < tlen? qlen : tlen) + 15) / 16 + 1; // must match kernel's n_col_
		int qlen_ = (qlen + 15) / 16;

		const auto start = std::chrono::high_resolution_clock::now();

		CHECK(hipMalloc((void**)&qseq_d, qlen_*16 *sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&tseq_d, tlen_*16 *sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&mat_d, 25*sizeof(int8_t)));
		CHECK(hipMalloc((void**)&ez_d, sizeof(ksw_extz_t)));
		CHECK(hipMalloc((void**)&u, tlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&v, tlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x, tlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&y, tlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&x2, tlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&donor, tlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&acceptor, tlen_ * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&s, (tlen_ + qlen_ + 1) * 16 * sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&p, (((size_t)(qlen + tlen - 1)) * (n_col_) + 1) * 16 * sizeof(int8_t)));
		CHECK(hipMalloc((void**)&H, tlen_ * 16 * sizeof(int32_t)));
		if (!(flag&KSW_EZ_SCORE_ONLY)) CHECK(hipMalloc((void**)&off_d, (qlen + tlen - 1) * sizeof(int)));
		if (!(flag&KSW_EZ_SCORE_ONLY)) CHECK(hipMalloc((void**)&off_r_d, (qlen + tlen - 1) * sizeof(int)));

		CHECK(hipMemset(ez_d, 0, sizeof(ksw_extz_t)));

		CHECK(hipMemcpy(qseq_d, rev_qseq.data(), qlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tseq_d, tseq, tlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(mat_d, mat, 25*sizeof(uint8_t), hipMemcpyHostToDevice));

		// long_thres controls when a splice state (state==3) is treated as an
		// intron (CIGAR N) instead of a deletion.
		int long_thres = (q2 - q) / e - 1;
		if (q2 > q + e + long_thres * e)
			++long_thres;

		// Ensure both kernel and backtrack see the same splice/rev flags
		int flag_kernel = flag | KSW_EZ_SPLICE_FOR | KSW_EZ_REV_CIGAR;

		ksw_exts2_gpu<<<1, 64>>>(
			u, v, x, y, x2, s, p, H, off_d, off_r_d, acceptor, donor,
			qlen, qseq_d, tlen, tseq_d, m, mat_d, q, e, q2, noncan, zdrop, junc_bonus, junc_pen, flag_kernel, 0, ez_d);
		// ksw_extd2_gpu(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, q2, e2, w, zdrop, 0, flag, ez);	
		CHECK(hipGetLastError());											
		CHECK(hipDeviceSynchronize());

		CHECK(hipMemcpy(ez, ez_d, sizeof(ksw_extz_t), hipMemcpyDeviceToHost));

		const auto end = std::chrono::high_resolution_clock::now();
		int8_t *p_host;
		p_host = (int8_t*)malloc((((size_t)(qlen + tlen - 1)) * n_col_ + 1) *16* sizeof(int8_t));
		CHECK(hipMemcpy(p_host, p, (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t), hipMemcpyDeviceToHost));

		int *off = nullptr, *off_end = nullptr;
		if (!(flag & KSW_EZ_SCORE_ONLY)) {
			off = (int*)malloc((qlen + tlen - 1) * sizeof(int));
			off_end = (int*)malloc((qlen + tlen - 1) * sizeof(int));
			CHECK(hipMemcpy(off, off_d, (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));
			CHECK(hipMemcpy(off_end, off_r_d, (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));
		}
		
		int end_bonus = 0;
		int rev_cigar = !!(flag_kernel & KSW_EZ_REV_CIGAR);
		if (!ez->zdropped && !(flag&KSW_EZ_EXTZ_ONLY)) {
			ksw_backtrack(km, 1, rev_cigar, long_thres, (uint8_t*)p_host, off, off_end, n_col_*16, tlen-1, qlen-1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
			printf("CIGAR string: ");  
			for (int i = 0; i < ez->n_cigar; ++i) {  
				printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);  
			}  
			printf("\n"); 
		} else if (!ez->zdropped && (flag&KSW_EZ_EXTZ_ONLY) && ez->mqe + end_bonus > (int)ez->max) {
			ez->reach_end = 1;
			ksw_backtrack(km, 1, rev_cigar, long_thres, (uint8_t*)p_host, off, off_end, n_col_*16, ez->mqe_t, qlen-1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
			printf("CIGAR string: ");  
			for (int i = 0; i < ez->n_cigar; ++i) {  
				printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);  
			}  
			printf("\n"); 
		} else if (ez->max_t >= 0 && ez->max_q >= 0) {
			ksw_backtrack(km, 1, rev_cigar, long_thres, (uint8_t*)p_host, off, off_end, n_col_*16, ez->max_t, ez->max_q, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
			printf("CIGAR string: ");  
			for (int i = 0; i < ez->n_cigar; ++i) {  
				printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);  
			}  
			printf("\n"); 
		}
		
		if (off) free(off);
		if (off_end) free(off_end);

		// std::chrono::duration<double> time_k = (end_k - start_k);
		// printf("%f\n", time_k.count());

		std::chrono::duration<double> time = (end - start);
		diff += time.count();

		printf("This score is from exts2_gpu: %d\n", ez->score);
		free(p_host);
		// std::chrono::duration<double> time = (end - start);
		// diff += time.count();

		// printf("%d\n", ez->score);

		CHECK(hipFree(qseq_d));
		CHECK(hipFree(tseq_d));
		CHECK(hipFree(mat_d));
		CHECK(hipFree(ez_d));
		CHECK(hipFree(u));
		CHECK(hipFree(v));
		CHECK(hipFree(x));
		CHECK(hipFree(y));
		CHECK(hipFree(x2));
		CHECK(hipFree(s));
		CHECK(hipFree(p));
		CHECK(hipFree(H));
		if (!(flag&KSW_EZ_SCORE_ONLY)) CHECK(hipFree(off_d));
		if (!(flag&KSW_EZ_SCORE_ONLY)) CHECK(hipFree(off_r_d));

		rev_qseq.clear();

	}
	else if (strcmp(algo, "extz2_gpu_single") == 0){
#ifdef EXTZ2_PRESET
		q = 4, e = 2, zdrop = 400;
#endif

		uint8_t *qseq_d, *tseq_d;
		int8_t *mat_d;
		ksw_extz_t *ez_d;
		int32_t* H; 
		uint8_t *mem, *mem2;
		int* off_d;

		CHECK(hipSetDevice(0));

		CHECK(hipMalloc((void**)&qseq_d, qlen*sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&tseq_d, tlen*sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&mat_d, 25*sizeof(int8_t)));
		CHECK(hipMalloc((void**)&ez_d, sizeof(ksw_extz_t)));

		uint32_t ncol = qlen < tlen ? qlen : tlen;
		// ncol = ((ncol < w + 1? ncol : w + 1) + VECT_SIZE - 1) / VECT_SIZE + 1;

		// alignment data structures needed in the kernel
		CHECK(hipMalloc((void**)&mem, (((tlen + VECT_SIZE - 1)/VECT_SIZE + 1)*8 + ((qlen + VECT_SIZE - 1)/VECT_SIZE) + 1)*VECT_SIZE));
		CHECK(hipMalloc((void**)&mem2, (((size_t)(qlen + tlen - 1)) * (ncol) + 1) * VECT_SIZE));
		CHECK(hipMalloc((void**)&H, ((tlen + 16 - 1)/16) * 16 * sizeof(int32_t)));
		CHECK(hipMalloc((void**)&off_d, (qlen + tlen - 1) * sizeof(int) * 2 ));

		CHECK(hipMemset(ez_d, 0, sizeof(ksw_extz_t)));
		CHECK(hipMemset(mem, 0, (((tlen + VECT_SIZE - 1)/VECT_SIZE)*8 + ((qlen + VECT_SIZE - 1)/VECT_SIZE) + 1)*VECT_SIZE));
		CHECK(hipMemset(mem2, 0, (((size_t)(qlen + tlen - 1)) * (ncol) + 1) * VECT_SIZE));
		CHECK(hipMemset(H, 0, ((tlen + VECT_SIZE - 1)/VECT_SIZE) * VECT_SIZE * sizeof(int32_t)));
		CHECK(hipMemset(off_d, 0, (qlen + tlen - 1) * sizeof(int) * 2 ));


		CHECK(hipMemcpy(qseq_d, qseq, qlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tseq_d, tseq, tlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(mat_d, mat, 25*sizeof(uint8_t), hipMemcpyHostToDevice));

		ksw_extz2_gpu_single<<<1, 1>>>(// km, 
			mem, mem2, H, off_d,
			qlen, qseq_d, tlen, tseq_d, m, mat_d, q, e, w, zdrop, 0, flag, ez_d);
		// ksw_extz2_gpu(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, w, zdrop, 0, flag, ez);
		CHECK(hipDeviceSynchronize());

		CHECK(hipMemcpy(ez, ez_d, sizeof(ksw_extz_t), hipMemcpyDeviceToHost));

		// printf ("%d\n", ez->score);

		CHECK(hipFree(qseq_d));
		CHECK(hipFree(tseq_d));
		CHECK(hipFree(mat_d));
		CHECK(hipFree(ez_d));
		CHECK(hipFree(mem));
		CHECK(hipFree(mem2));
		CHECK(hipFree(H));
		CHECK(hipFree(off_d));
	}
	else if (strcmp(algo, "extd2_gpu_single") == 0){
#ifdef EXTD2_PRESET		
		// Default minimap2 settings
		int8_t a = 2, b = 4, q = 4, e = 2, q2 = 24, e2 = 1;
		int zdrop = 400;
		ksw_gen_simple_mat(5, mat, a, -b);
#endif

		uint8_t *qseq_d, *tseq_d;
		int8_t *mat_d;
		ksw_extz_t *ez_d;
		int32_t* H; 
		uint8_t *mem, *mem2;
		int* off_d;

		CHECK(hipSetDevice(0));

		CHECK(hipMalloc((void**)&qseq_d, qlen*sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&tseq_d, tlen*sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&mat_d, 25*sizeof(int8_t)));
		CHECK(hipMalloc((void**)&ez_d, sizeof(ksw_extz_t)));

		uint32_t ncol = qlen < tlen ? qlen : tlen;
		// ncol = ((ncol < w + 1? ncol : w + 1) + VECT_SIZE - 1) / VECT_SIZE + 1;

		// alignment data structures needed in the kernel
		CHECK(hipMalloc((void**)&mem, (((tlen + VECT_SIZE - 1)/VECT_SIZE + 1)*8 + ((qlen + VECT_SIZE - 1)/VECT_SIZE) + 1)*VECT_SIZE));
		CHECK(hipMalloc((void**)&mem2, (((size_t)(qlen + tlen - 1)) * (ncol) + 1) * VECT_SIZE));
		CHECK(hipMalloc((void**)&H, ((tlen + VECT_SIZE - 1)/VECT_SIZE) * VECT_SIZE * sizeof(int32_t)));
		CHECK(hipMalloc((void**)&off_d, (qlen + tlen - 1) * sizeof(int) * 2 ));

		CHECK(hipMemset(ez_d, 0, sizeof(ksw_extz_t)));
		CHECK(hipMemset(mem, 0, (((tlen + VECT_SIZE - 1)/VECT_SIZE)*8 + ((qlen + VECT_SIZE - 1)/VECT_SIZE) + 1)*VECT_SIZE));
		CHECK(hipMemset(mem2, 0, (((size_t)(qlen + tlen - 1)) * (ncol) + 1) * VECT_SIZE ));
		CHECK(hipMemset(H, 0, ((tlen + VECT_SIZE - 1)/VECT_SIZE) * VECT_SIZE * sizeof(int32_t)));
		CHECK(hipMemset(off_d, 0, (qlen + tlen - 1) * sizeof(int) * 2 ));


		CHECK(hipMemcpy(qseq_d, qseq, qlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tseq_d, tseq, tlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(mat_d, mat, 25*sizeof(uint8_t), hipMemcpyHostToDevice));

		ksw_extd2_gpu_single<<<1, 1>>>(// km_d, 
			mem, mem2, H, off_d,
			qlen, qseq_d, tlen, tseq_d, m, mat_d, q, e, q2, e2, w, zdrop, 0, flag, ez_d);	
		// ksw_extd2_gpu(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, q2, e2, w, zdrop, 0, flag, ez);	
		CHECK(hipDeviceSynchronize());

		CHECK(hipMemcpy(ez, ez_d, sizeof(ksw_extz_t), hipMemcpyDeviceToHost));

		// printf ("%d\n", ez->score);

		CHECK(hipFree(qseq_d));
		CHECK(hipFree(tseq_d));
		CHECK(hipFree(mat_d));
		CHECK(hipFree(ez_d));
		CHECK(hipFree(mem));
		CHECK(hipFree(mem2));
		CHECK(hipFree(H));
		CHECK(hipFree(off_d));
	}
	else if (strcmp(algo, "exts2_gpu_single") == 0){
#ifdef SPLICE_PRESET
		// Default minimap2 settings for spliced alignment 
		int8_t a = 2, b = 4, q = 4, e = 2, q2 = 24, noncan = 0;
		int w = 5, flag = 0, zdrop = 400, junc_pen = 0, junc_bonus = 0; // e2 = 9;
#else   // ksw2 default settings
		int8_t junc_bonus = 0, a = 1, b = 2, noncan = 4;
		q = 2, e = 1, q2 = 32;
#endif
		ksw_gen_simple_mat(5, mat, a, b);

		uint8_t *qseq_d, *tseq_d;
		int8_t *mat_d;
		ksw_extz_t *ez_d;
		int32_t* H; 
		uint8_t *mem, *mem2;
		int* off_d;

		CHECK(hipSetDevice(0));

		CHECK(hipMalloc((void**)&qseq_d, qlen*sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&tseq_d, tlen*sizeof(uint8_t)));
		CHECK(hipMalloc((void**)&mat_d, 25*sizeof(int8_t)));
		CHECK(hipMalloc((void**)&ez_d, sizeof(ksw_extz_t)));

		uint32_t ncol = qlen < tlen ? qlen : tlen;
		// ncol = ((ncol < w + 1? ncol : w + 1) + VECT_SIZE - 1) / VECT_SIZE + 1;

		// alignment data structures needed in the kernel
		CHECK(hipMalloc((void**)&mem, (((tlen + VECT_SIZE - 1)/VECT_SIZE + 1)*8 + ((qlen + VECT_SIZE - 1)/VECT_SIZE) + 1)*VECT_SIZE));
		CHECK(hipMalloc((void**)&mem2, (((size_t)(qlen + tlen - 1)) * (ncol) + 1) * VECT_SIZE));
		CHECK(hipMalloc((void**)&H, ((tlen + VECT_SIZE - 1)/VECT_SIZE) * VECT_SIZE * sizeof(int32_t)));
		CHECK(hipMalloc((void**)&off_d, (qlen + tlen - 1) * sizeof(int) * 2 ));

		CHECK(hipMemset(ez_d, 0, sizeof(ksw_extz_t)));
		CHECK(hipMemset(mem, 0, (((tlen + VECT_SIZE - 1)/VECT_SIZE)*8 + ((qlen + VECT_SIZE - 1)/VECT_SIZE) + 1)*VECT_SIZE));
		CHECK(hipMemset(mem2, 0, (((size_t)(qlen + tlen - 1)) * (ncol) + 1) * VECT_SIZE));
		CHECK(hipMemset(H, 0, ((tlen + VECT_SIZE - 1)/VECT_SIZE) * VECT_SIZE * sizeof(int32_t)));
		CHECK(hipMemset(off_d, 0, (qlen + tlen - 1) * sizeof(int) * 2 ));

		CHECK(hipMemcpy(qseq_d, qseq, qlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(tseq_d, tseq, tlen*sizeof(uint8_t), hipMemcpyHostToDevice));
		CHECK(hipMemcpy(mat_d, mat, 25*sizeof(uint8_t), hipMemcpyHostToDevice));

		ksw_exts2_gpu_single<<<1,1>>>(// km, 
			mem, mem2, H, off_d,
			qlen, qseq_d, tlen, tseq_d, m, mat_d, q, e, q2, noncan, zdrop, junc_bonus, junc_pen, flag|KSW_EZ_SPLICE_FOR, 0, ez_d);
		// ksw_exts2_gpu(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, q, e, q2, noncan, zdrop, junc_bonus, junc_pen, flag|KSW_EZ_SPLICE_FOR, 0, ez);
			
		CHECK(hipDeviceSynchronize());

		CHECK(hipMemcpy(ez, ez_d, sizeof(ksw_extz_t), hipMemcpyDeviceToHost));

		// printf ("%d\n", ez->score);

		CHECK(hipFree(qseq_d));
		CHECK(hipFree(tseq_d));
		CHECK(hipFree(mat_d));
		CHECK(hipFree(ez_d));
		CHECK(hipFree(mem));
		CHECK(hipFree(mem2));
		CHECK(hipFree(H));
		CHECK(hipFree(off_d));
	}
	else if (strcmp(algo, "test") == 0) ksw_extd2_sse(km, qlen, (uint8_t*)qseq, tlen, (uint8_t*)tseq, m, mat, 4, 2, 24, 1, 751, 400, 0, 8, ez);
#ifdef HAVE_GABA
	else if (strcmp(algo, "gaba") == 0) { // libgaba. Note that gaba may not align to the end
		int buf_len = 0x10000;
		char *cigar = (char*)calloc(buf_len, 1);
		for (i = 0; i < qlen; ++i)
			qseq[i] = qseq[i] < 4? 1<<qseq[i] : 15;
		for (i = 0; i < tlen; ++i)
			tseq[i] = tseq[i] < 4? 1<<tseq[i] : 15;
		struct gaba_section_s qs = gaba_build_section(0, qseq, qlen);
		struct gaba_section_s ts = gaba_build_section(2, tseq, tlen);

		gaba_t *ctx = gaba_init(GABA_PARAMS(.xdrop = (zdrop<120?zdrop:120), GABA_SCORE_SIMPLE(mat[0], abs(mat[1]), q, e)));
		void const *lim = (void const *)0x800000000000;
		gaba_dp_t *dp = gaba_dp_init(ctx, lim, lim);
		struct gaba_fill_s *f = gaba_dp_fill_root(dp, &qs, 0, &ts, 0);
		f = gaba_dp_fill(dp, f, &qs, &ts);
		gaba_alignment_t *r = gaba_dp_trace(dp, 0, f, 0);
		ez->score = r->score;
		gaba_dp_dump_cigar_forward(cigar, buf_len, r->path->array, 0, r->path->len);
		printf("gaba cigar: %s\n", cigar);
		gaba_dp_clean(dp);
		gaba_clean(ctx);
		free(cigar);
	}
#endif
#ifdef HAVE_PARASAIL
	else if (strncmp(algo, "ps_", 3) == 0) {
		parasail_matrix_t *ps_mat;
		parasail_function_t *func;
		parasail_result_t *res;
		ps_mat = parasail_matrix_create("ACGTN", mat[0], mat[1]); // TODO: call parasail_matrix_set_value() to change N<->A/C/G/T scores
		func = parasail_lookup_function(algo + 3);
		if (func == 0) {
			fprintf(stderr, "ERROR: can't find parasail function '%s'\n", algo + 3);
			exit(1);
		}
		res = func(qseq_, qlen, tseq_, tlen, q+e, e, ps_mat);
		ez->score = res->score;
		parasail_matrix_free(ps_mat);
		parasail_result_free(res);
	}
#endif
	else {
		fprintf(stderr, "ERROR: can't find algorithm '%s'\n", algo);
		exit(1);
	}
	
	free(qseq);
	free(tseq);
	
}

static void print_aln(const char *tname, const char *qname, ksw_extz_t *ez)
{
	// printf("%s\t%s\t%d", tname, qname, ez->score);
	// printf("\t%d\t%d\t%d", ez->max, ez->max_t, ez->max_q);
	// if (ez->n_cigar > 0) {
	// 	int i;
	// 	putchar('\t');
	// 	for (i = 0; i < ez->n_cigar; ++i)
	// 		printf("%d%c", ez->cigar[i]>>4, "MID"[ez->cigar[i]&0xf]);
	// }
	// putchar('\n');
}

#define REALLOC(ptr, len) ((ptr) = (__typeof__(ptr))realloc((ptr), (len) * sizeof(*(ptr))))

#define EXPAND(a, m) do { \
		(m) = (m)? (m) + ((m)>>1) : 16; \
		REALLOC((a), (m)); \
	} while (0)

typedef struct {
	char *name;
	char *seq;
} named_seq_t;

int main(int argc, char *argv[])
{
	void *km = 0;
	int8_t a = 2, b = 4, q = 4, e = 2, q2 = 13, e2 = 1;
	int c, i, pair = 1, w = -1, flag = 0, rep = 1, zdrop = -1, no_kalloc = 0, junc_pen = 5;
	char *algo = "extd", *s;
	int8_t mat[25];
	ksw_extz_t ez;
	gzFile fp[2];

	std::vector<std::string> query_batch;
	std::vector<std::string> target_batch;

	int counter_GPU = 0;
	CHECK(hipGetDeviceCount(&counter_GPU));
	// std::cout << "Available devices: " << counter_GPU << std::endl;

	CHECK(hipSetDevice(0));
	CHECK(hipDeviceReset());

	size_t tot, avail, required = 0;
	CHECK(hipMemGetInfo(&avail, &tot));
	required = (25 * sizeof(int8_t));
	avail = avail - (1024*1024*1024); 

	double time = 0.0;

	// hipDeviceProp_t prop;
	// CHECK(hipGetDeviceProperties(&prop, 0));
	// std::cout << "multiProcessorCount: " << prop.multiProcessorCount << std::endl;
	// std::cout << "maxBlocksPerMultiProcessor: " << prop.maxBlocksPerMultiProcessor << std::endl;
	// std::cout << "sharedMemPerBlock: " << prop.sharedMemPerBlock << std::endl;
	// std::cout << "sharedMemPerMultiprocessor: " << prop.sharedMemPerMultiprocessor << std::endl;

	// @todo: add junc_pen as a cli option
	while ((c = getopt(argc, argv, "t:w:R:rsgz:A:B:O:E:Ka:jp")) >= 0) {
		if (c == 't') algo = optarg;
		else if (c == 'w') w = atoi(optarg);
		else if (c == 'R') rep = atoi(optarg);
		else if (c == 'z') zdrop = atoi(optarg);
		else if (c == 'r') flag |= KSW_EZ_RIGHT;
		else if (c == 's') flag |= KSW_EZ_SCORE_ONLY;
		else if (c == 'g') flag |= KSW_EZ_APPROX_MAX | KSW_EZ_APPROX_DROP;
		else if (c == 'K') no_kalloc = 1;
		else if (c == 'A') a = atoi(optarg);
		else if (c == 'B') b = atoi(optarg);
		else if (c == 'a') pair = 0;
		else if (c == 'O') {
			q = q2 = strtol(optarg, &s, 10);
			if (*s == ',') q2 = strtol(s+1, &s, 10);
		} else if (c == 'E') {
			e = e2 = strtol(optarg, &s, 10);
			if (*s == ',') e2 = strtol(s+1, &s, 10);
		}
	}

	if (argc - optind < 2) {
		fprintf(stderr, "Usage: ksw2-test [options] <DNA-target> <DNA-query>\n");
		fprintf(stderr, "Options:\n");
		fprintf(stderr, "  -t STR        algorithm: gg, gg2, gg2_sse, extz, extz2_sse, extd, extd2_sse [%s]\n", algo);
		fprintf(stderr, "  -R INT        repeat INT times (for benchmarking) [1]\n");
		fprintf(stderr, "  -w INT        band width [inf]\n");
		fprintf(stderr, "  -z INT        Z-drop [%d]\n", zdrop);
		fprintf(stderr, "  -r            gap right alignment\n");
		fprintf(stderr, "  -s            score only\n");
		fprintf(stderr, "  -A INT        match score [%d]\n", a);
		fprintf(stderr, "  -B INT        mismatch penalty [%d]\n", b);
		fprintf(stderr, "  -O INT[,INT]  gap open penalty [%d,%d]\n", q, q2);
		fprintf(stderr, "  -E INT[,INT]  gap extension penalty [%d,%d]\n", e, e2);
		fprintf(stderr, "  -a            all vs all\n");
		return 1;
	}
	
#ifdef HAVE_KALLOC
	km = no_kalloc? 0 : km_init();
#endif

	memset(&ez, 0, sizeof(ksw_extz_t));
	ksw_gen_simple_mat(5, mat, a, -b);
	// int8_t *addr;
	// CHECK(hipGetSymbolAddress((void**)&addr, mat_d));
	// CHECK(hipMemcpyToSymbol(addr, mat, 25 * sizeof(int8_t), 0, hipMemcpyHostToDevice));

	fp[0] = gzopen(argv[optind], "r");
	fp[1] = gzopen(argv[optind+1], "r");

	if (fp[0] == 0 && fp[1] == 0) {
		auto start = std::chrono::high_resolution_clock::now();
		global_aln(algo, km, argv[optind+1], argv[optind], 5, mat, q, e, q2, e2, w, zdrop, flag, &ez, junc_pen, query_batch, target_batch, avail, &required, false);
		auto end = std::chrono::high_resolution_clock::now();
		auto duration = (end - start);
		time += duration.count();
		print_aln("first", "second", &ez);
	} else if (fp[0] && fp[1]) {
		kseq_t *ks[2];
		ks[0] = kseq_init(fp[0]);
		ks[1] = kseq_init(fp[1]);
		if (pair) { // pairwise alignment, i.e., 1st query against 1st target etc.
			while (kseq_read(ks[0]) > 0) {
				if (kseq_read(ks[1]) <= 0) break;
				for (i = 0; i < rep; ++i){
					auto start = std::chrono::high_resolution_clock::now();
					global_aln(algo, km, ks[1]->seq.s, ks[0]->seq.s, 5, mat, q, e, q2, e2, w, zdrop, flag, &ez, junc_pen, query_batch, target_batch, avail, &required, false);
					auto end = std::chrono::high_resolution_clock::now();
					auto duration = (end - start);
					time += duration.count();
				}
				print_aln(ks[0]->name.s, ks[1]->name.s, &ez);
			}
		} else { // all-vs-all alignment, i.e., 1st query vs 1st target, 2nd target, 3rd target etc.
			int i, m_seq = 0, n_seq = 0;
			named_seq_t *seq = 0;
			while (kseq_read(ks[0]) > 0) {
				named_seq_t *s;
				if (n_seq == m_seq) EXPAND(seq, m_seq);
				s = &seq[n_seq++];
				s->name = strdup(ks[0]->name.s);
				s->seq = strdup(ks[0]->seq.s);
			}
			while (kseq_read(ks[1]) > 0) {
				for (i = 0; i < n_seq; ++i) {
					auto start = std::chrono::high_resolution_clock::now();
					global_aln(algo, km, ks[1]->seq.s, seq[i].seq, 5, mat, q, e, q2, e2, w, zdrop, flag, &ez, junc_pen, query_batch, target_batch, avail, &required, false);
					// print_aln(seq[i].name, ks[1]->name.s, &ez);
					auto end = std::chrono::high_resolution_clock::now();
					auto duration = (end - start);
					time += duration.count();
				}
			}
			for (i = 0; i < n_seq; ++i) {
				free(seq[i].name);
				free(seq[i].seq);
			}
			free(seq);
		}

		if(target_batch.size() != 0 && query_batch.size() != 0){
			global_aln(algo, km, " ", " ", 5, mat, q, e, q2, e2, w, zdrop, flag, &ez, junc_pen, query_batch, target_batch, avail, &required, true);
		}			

		kseq_destroy(ks[0]);
		kseq_destroy(ks[1]);
		gzclose(fp[0]);
		gzclose(fp[1]);
	}

	printf("%f\n", diff);
	printf("%ld\n", cells);

#ifdef HAVE_KALLOC
	if (ez.cigar != NULL) kfree(km, ez.cigar);
	km_destroy(km);
#endif


	return 0;
}