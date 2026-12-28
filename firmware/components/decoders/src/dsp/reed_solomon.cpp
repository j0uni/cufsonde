/*
 * General purpose Reed-Solomon decoder for 8-bit symbols or less
 * Copyright 2003 Phil Karn, KA9Q
 * May be used under the terms of the GNU Lesser General Public License (LGPL)
 *
 * Copyright 2016 Hannes Schmelzer, OE5HPM
 *   doing several cleanups and architecture changes, no functional change yet
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/rsc_decode.cpp (decode_rs_char), see
 * cuf/dsp/reed_solomon.hpp for what changed. The DEBUG-only self checks were left out.
 */
#include "cuf/dsp/reed_solomon.hpp"

#include <cstring>

namespace cuf::dsp {

#define MODNN(x) modnn(x)
#define MIN(a, b) ((a) < (b) ? (a) : (b))

int ReedSolomon::decode(std::span<std::uint8_t> data_span, std::span<int> eras_span, int no_eras) const
{
    if (!valid_) return -1;
    if (data_span.size() < static_cast<std::size_t>(nn_ - pad_)) return -1;
    if (no_eras < 0 || no_eras > nroots_ || static_cast<std::size_t>(no_eras) > eras_span.size()) return -1;

    unsigned char *data = data_span.data();
    const int *eras_pos = eras_span.data();

    int retval;
    int deg_lambda, el, deg_omega;
    int i, j, r, k;

    unsigned char u, q, tmp, num1, num2, den, discr_r;
    unsigned char lambda[kMaxRoots + 1], s[kMaxRoots]; /* Err+Eras Locator poly
                                                        * and syndrome poly */
    unsigned char b[kMaxRoots + 1], t[kMaxRoots + 1], omega[kMaxRoots + 1];
    unsigned char root[kMaxRoots], reg[kMaxRoots + 1], loc[kMaxRoots];
    int syn_error, count;

    /* form the syndromes; i.e., evaluate data(x) at roots of g(x) */
    for (i = 0; i < nroots_; i++)
        s[i] = data[0];

    for (j = 1; j < nn_ - pad_; j++) {
        for (i = 0; i < nroots_; i++) {
            if (s[i] == 0) {
                s[i] = data[j];
            } else {
                s[i] = data[j] ^ alpha_to_[MODNN(index_of_[s[i]] + (fcr_ + i) * prim_)];
            }
        }
    }

    /* Convert syndromes to index form, checking for nonzero condition */
    syn_error = 0;
    for (i = 0; i < nroots_; i++) {
        syn_error |= s[i];
        s[i] = index_of_[s[i]];
    }

    if (!syn_error) {
        /* if syndrome is zero, data[] is a codeword and there are no
         * errors to correct. So return data[] unmodified
         */
        count = 0;
        goto finish;
    }
    memset(&lambda[1], 0, nroots_ * sizeof(lambda[0]));
    lambda[0] = 1;

    if (no_eras > 0) {
        /* Init lambda to be the erasure locator polynomial */
        lambda[1] = alpha_to_[MODNN(prim_ * (nn_ - 1 - eras_pos[0]))];
        for (i = 1; i < no_eras; i++) {
            u = MODNN(prim_ * (nn_ - 1 - eras_pos[i]));
            for (j = i + 1; j > 0; j--) {
                tmp = index_of_[lambda[j - 1]];
                if (tmp != nn_)
                    lambda[j] ^= alpha_to_[MODNN(u + tmp)];
            }
        }
    }
    for (i = 0; i < nroots_ + 1; i++)
        b[i] = index_of_[lambda[i]];

    /*
     * Begin Berlekamp-Massey algorithm to determine error+erasure
     * locator polynomial
     */
    r = no_eras;
    el = no_eras;
    while (++r <= nroots_) { /* r is the step number */
        /* Compute discrepancy at the r-th step in poly-form */
        discr_r = 0;
        for (i = 0; i < r; i++) {
            if ((lambda[i] != 0) && (s[r - i - 1] != nn_)) {
                discr_r ^= alpha_to_[MODNN(index_of_[lambda[i]] + s[r - i - 1])];
            }
        }
        discr_r = index_of_[discr_r]; /* Index form */
        if (discr_r == nn_) {
            /* 2 lines below: B(x) <-- x*B(x) */
            memmove(&b[1], b, nroots_ * sizeof(b[0]));
            b[0] = nn_;
        } else {
            /* 7 lines below: T(x) <-- lambda(x) - discr_r*x*b(x) */
            t[0] = lambda[0];
            for (i = 0; i < nroots_; i++) {
                if (b[i] != nn_)
                    t[i + 1] = lambda[i + 1] ^ alpha_to_[MODNN(discr_r + b[i])];
                else
                    t[i + 1] = lambda[i + 1];
            }
            if (2 * el <= r + no_eras - 1) {
                el = r + no_eras - el;
                /*
                 * 2 lines below: B(x) <-- inv(discr_r) *
                 * lambda(x)
                 */
                for (i = 0; i <= nroots_; i++)
                    b[i] = (lambda[i] == 0) ? nn_ : MODNN(index_of_[lambda[i]] - discr_r + nn_);
            } else {
                /* 2 lines below: B(x) <-- x*B(x) */
                memmove(&b[1], b, nroots_ * sizeof(b[0]));
                b[0] = nn_;
            }
            memcpy(lambda, t, (nroots_ + 1) * sizeof(t[0]));
        }
    }

    /* Convert lambda to index form and compute deg(lambda(x)) */
    deg_lambda = 0;
    for (i = 0; i < nroots_ + 1; i++) {
        lambda[i] = index_of_[lambda[i]];
        if (lambda[i] != nn_)
            deg_lambda = i;
    }
    /* Find roots of the error+erasure locator polynomial by Chien search */
    memcpy(&reg[1], &lambda[1], nroots_ * sizeof(reg[0]));
    count = 0; /* Number of roots of lambda(x) */
    for (i = 1, k = iprim_ - 1; i <= nn_; i++, k = MODNN(k + iprim_)) {
        q = 1; /* lambda[0] is always 0 */
        for (j = deg_lambda; j > 0; j--) {
            if (reg[j] != nn_) {
                reg[j] = MODNN(reg[j] + j);
                q ^= alpha_to_[reg[j]];
            }
        }
        if (q != 0)
            continue; /* Not a root */
        /* store root (index-form) and error location number */
        root[count] = i;
        loc[count] = k;
        /* If we've already found max possible roots,
         * abort the search to save time
         */
        if (++count == deg_lambda)
            break;
    }
    if (deg_lambda != count) {
        /*
         * deg(lambda) unequal to number of roots => uncorrectable
         * error detected
         */
        count = -1;
        goto finish;
    }
    /*
     * Compute err+eras evaluator poly omega(x) = s(x)*lambda(x) (modulo
     * x**nroots). in index form. Also find deg(omega).
     */
    deg_omega = deg_lambda - 1;
    for (i = 0; i <= deg_omega; i++) {
        tmp = 0;
        for (j = i; j >= 0; j--) {
            if ((s[i - j] != nn_) && (lambda[j] != nn_))
                tmp ^= alpha_to_[MODNN(s[i - j] + lambda[j])];
        }
        omega[i] = index_of_[tmp];
    }
    /*
     * Compute error values in poly-form. num1 = omega(inv(X(l))), num2 =
     * inv(X(l))**(fcr-1) and den = lambda_pr(inv(X(l))) all in poly-form
     */
    for (j = count - 1; j >= 0; j--) {
        num1 = 0;
        for (i = deg_omega; i >= 0; i--) {
            if (omega[i] != nn_)
                num1 ^= alpha_to_[MODNN(omega[i] + i * root[j])];
        }
        num2 = alpha_to_[MODNN(root[j] * (fcr_ - 1) + nn_)];
        den = 0;

        /* lambda[i+1] for i even is the formal derivative lambda_pr of lambda[i] */
        for (i = MIN(deg_lambda, nroots_ - 1) & ~1; i >= 0; i -= 2) {
            if (lambda[i + 1] != nn_)
                den ^= alpha_to_[MODNN(lambda[i + 1] + i * root[j])];
        }
        /* Apply error to data */
        if (num1 != 0 && loc[j] >= pad_) {
            data[loc[j] - pad_] ^= alpha_to_[MODNN(index_of_[num1] + index_of_[num2] + nn_ - index_of_[den])];
        }
    }
finish:
    for (i = 0; i < count && static_cast<std::size_t>(i) < eras_span.size(); i++)
        eras_span[i] = loc[i];
    retval = count;

    return retval;
}

bool ReedSolomon::encode(std::span<const std::uint8_t> data, std::span<std::uint8_t> parity) const
{
    if (!valid_ || nroots_ == 0) return false;
    if (data.size() < static_cast<std::size_t>(nn_ - nroots_ - pad_)) return false;
    if (parity.size() < static_cast<std::size_t>(nroots_)) return false;

    unsigned char *bb = parity.data();
    memset(bb, 0, nroots_ * sizeof(bb[0]));
    for (int i = 0; i < nn_ - nroots_ - pad_; i++) {
        unsigned char feedback = index_of_[data[i] ^ bb[0]];
        if (feedback != nn_) { /* feedback term is non-zero */
            for (int j = 1; j < nroots_; j++)
                bb[j] ^= alpha_to_[MODNN(feedback + genpoly_[nroots_ - j])];
        }
        /* Shift */
        memmove(&bb[0], &bb[1], sizeof(bb[0]) * (nroots_ - 1));
        if (feedback != nn_)
            bb[nroots_ - 1] = alpha_to_[MODNN(feedback + genpoly_[0])];
        else
            bb[nroots_ - 1] = 0;
    }
    return true;
}

#undef MODNN
#undef MIN

}  // namespace cuf::dsp
