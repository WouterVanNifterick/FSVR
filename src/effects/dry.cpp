// effects/dry.cpp - the section with No Effects, for the bypass. Ours.
//
// With its three types at No Effect and its EQ flat, the section still runs every program: the base program, aux,
// and the windows' programs for a reverb and two choruses with their parameter words at zero. What still reaches the
// DAC then is the dry and insertion buses' path: aux's DC blockers, the mixer, the flat EQ's three bands and the
// volume, and the insertion window passing its input on. These are those statements of base.cpp, aux_window.cpp,
// dly_m00.cpp, var_m00.cpp and ins_m00.cpp, in their order, with the terms whose words No Effect leaves at zero left
// out. A term left out was always zero, and adding a zero changes no sum, so on the words of a section loaded with
// No Effects this computes what that section does, to the bit. Effects::runDry runs it; the self check holds the two
// together.

#include "effects/programs.h"

namespace fsvr::effects {

using namespace word;

// Steps 0x000-0x10f: base and aux, on the words already there
void dry_base(State& s)
{
	auto& r = s.r;
	auto& m = s.m;
	auto& out = s.out;
	auto const& k = s.k;
	auto const& in = s.in;

	// the insertion's return, as the window left it
	double const insL = sat((k[0x006] * r[17]) + 0.0);
	double const insR = sat((k[0x007] * r[18]) + 0.0);

	// the EQ's three bands on the last mix, left and right
	double const lowL  = sat(((k[0x06a] * r[9]) + sum(k[0x066] * r[24], k[0x067] * r[23], k[0x068] * r[25], k[0x069] * r[26])) * 4.0);
	double const midL  = sat(((k[0x06f] * lowL) + sum(k[0x06b] * r[26], k[0x06c] * r[25], k[0x06d] * r[27], k[0x06e] * r[28])) * 4.0);
	double const lowR  = sat(((k[0x0ba] * r[10]) + sum(k[0x0b6] * r[36], k[0x0b7] * r[35], k[0x0b8] * r[37], k[0x0b9] * r[38])) * 4.0);
	double const midR  = sat(((k[0x0bf] * lowR) + sum(k[0x0bb] * r[38], k[0x0bc] * r[37], k[0x0bd] * r[39], k[0x0be] * r[40])) * 4.0);
	double const highL = sat(((k[0x074] * midL) + sum(k[0x070] * r[28], k[0x071] * r[27], k[0x072] * r[29], k[0x073] * r[30])) * 16.0);
	double const highR = sat(((k[0x0c4] * midR) + sum(k[0x0c0] * r[40], k[0x0c1] * r[39], k[0x0c2] * r[41], k[0x0c3] * r[42])) * 16.0);

	// the insertion bus, past its DC blocker, into the window
	r[7] = sat(sum(k[0x05f] * r[32]) * 16.0);
	r[8] = sat(sum(k[0x056] * r[44]) * 16.0);
	r[17] = insL;
	r[18] = insR;

	// the right inputs this pass reads, and the volume
	m[5] = in[0][2];
	m[6] = in[0][0];
	m[17] = cell(sat(((k[0x0d0] * highR) + 0.0) * 16.0));
	out[0] = m[16];
	m[16] = cell(sat(((k[0x0cf] * highL) + 0.0) * 16.0));

	// the mix: the dry bus and the insertion's return
	double const lastL = r[9];
	r[9] = sat(sum(k[0x0e0] * r[31], k[0x0e5] * insL) * 4.0);
	double const lastR = r[10];
	r[10] = sat(sum(k[0x0d8] * r[43], k[0x0dd] * insR) * 4.0);

	// the EQ's state, left
	double const l23 = r[23];
	r[23] = lastL;
	double const l24 = r[24];
	r[24] = l23;
	double const l25 = r[25];
	r[25] = sat(((k[0x06a] * lastL) + sum(k[0x066] * l24, k[0x067] * l23, k[0x068] * r[25], k[0x069] * r[26])) * 4.0);
	double const l26 = r[26];
	r[26] = l25;
	double const l27 = r[27];
	r[27] = sat(((k[0x06f] * lowL) + sum(k[0x06b] * l26, k[0x06c] * l25, k[0x06d] * r[27], k[0x06e] * r[28])) * 4.0);
	double const l28 = r[28];
	r[28] = l27;
	double const l29 = r[29];
	r[29] = sat(((k[0x074] * midL) + sum(k[0x070] * l28, k[0x071] * l27, k[0x072] * r[29], k[0x073] * r[30])) * 16.0);
	r[30] = l29;

	// and right
	double const r35 = r[35];
	r[35] = lastR;
	double const r36 = r[36];
	r[36] = r35;
	double const r37 = r[37];
	r[37] = sat(((k[0x0ba] * lastR) + sum(k[0x0b6] * r36, k[0x0b7] * r35, k[0x0b8] * r[37], k[0x0b9] * r[38])) * 4.0);
	double const r38 = r[38];
	r[38] = r37;
	double const r39 = r[39];
	r[39] = sat(((k[0x0bf] * lowR) + sum(k[0x0bb] * r38, k[0x0bc] * r37, k[0x0bd] * r[39], k[0x0be] * r[40])) * 4.0);
	double const r40 = r[40];
	r[40] = r39;
	double const r41 = r[41];
	r[41] = sat(((k[0x0c4] * midR) + sum(k[0x0c0] * r40, k[0x0c1] * r39, k[0x0c2] * r[41], k[0x0c3] * r[42])) * 16.0);
	r[42] = r41;

	// aux: the right output, and the DC blockers of the dry and insertion buses (aux_window.cpp's first four units)
	out[8] = m[17];
	struct Unit { int state, diff, cell, gain; };
	constexpr Unit UNITS[4] = {{61, 31, 1, 0x0e9}, {62, 43, 6, 0x0ed}, {63, 32, 2, 0x0f1}, {64, 44, 5, 0x0f5}};
	for (Unit const& u : UNITS) {
		double const step = r[u.diff];
		r[u.diff] = sat((m[u.cell] - r[u.state]) * 2.0);
		r[u.state] = sat(k[u.gain] * step + sum(r[u.state]));
	}
}

// Steps 0x110 on: the windows, on this sample's bus words
void dry_windows(State& s)
{
	auto& r = s.r;
	auto& m = s.m;
	auto const& k = s.k;
	auto const& in = s.in;

	m[1] = in[0][8];    // the reverb delay window takes the dry bus's left
	m[2] = in[0][10];   // the variation window the insertion bus's

	// the insertion window, its chorus at rest: each side's input through four gains
	double const inR1 = sat(((k[0x1d9] * r[8]) + 0.0) * 2.0);
	double const inR2 = sat(((k[0x1dc] * inR1) + 0.0) * 2.0);
	double const inR3 = sat(((k[0x1e1] * inR2) + 0.0) * 2.0);
	double const inR4 = sat(((k[0x1e4] * inR3) + 0.0) * 4.0);
	double const inL1 = sat(((k[0x1bf] * r[7]) + 0.0) * 2.0);
	double const inL2 = sat(((k[0x1c2] * inL1) + 0.0) * 2.0);
	double const inL3 = sat(((k[0x1c7] * inL2) + 0.0) * 2.0);
	double const inL4 = sat(((k[0x1ca] * inL3) + 0.0) * 4.0);
	r[17] = sat(sum(k[0x1f3] * inL4) * 4.0);
	r[18] = sat(sum(k[0x1f6] * inR4) * 4.0);
}

}  // namespace fsvr::effects
