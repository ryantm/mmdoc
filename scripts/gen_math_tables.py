#!/usr/bin/env python3
# SPDX-License-Identifier: CC0-1.0
"""Generate compact, zero-relocation static lookup tables for src/math.c into
src/math_tables.h:
  1. Sorted TeX symbol/operator/accent/space table (MATH_SYMBOLS[])
  2. Sorted \\not negation combining table (MATH_NOT_TABLE[])
  3. Sorted named color table (MATH_COLORS[])
"""

from pathlib import Path

# Kind constants matching src/math.c
# MSYM_MI          = 0  (italic identifier, e.g. \alpha)
# MSYM_MI_NORMAL   = 1  (upright identifier, e.g. \Gamma, \infty)
# MSYM_MO          = 2  (operator / relation / arrow / punctuation)
# MSYM_MO_BIGOP    = 3  (big operator with movablelimits=true, e.g. \sum)
# MSYM_MO_INT      = 4  (integral with movablelimits=false, e.g. \int)
# MSYM_MO_OPEN     = 5  (opening delimiter / fence)
# MSYM_MO_CLOSE    = 6  (closing delimiter / fence)
# MSYM_OP          = 7  (named upright operator without limits, e.g. \sin)
# MSYM_OP_LIMITS   = 8  (named upright operator with movablelimits, e.g. \lim)
# MSYM_ACCENT      = 9  (combining/spacing accent for \hat, \vec, etc.)
# MSYM_SPACE       = 10 (horizontal space in em, value stored in utf8 string)
# MSYM_TEXT        = 11 (text-like symbol, e.g. \S, \P)

# Flags bitmask:
# MSYM_F_STRETCHY  = 1 << 0
# MSYM_F_SYMMETRIC = 1 << 1
# MSYM_F_LARGEOP   = 1 << 2
# MSYM_F_REL       = 1 << 3
# MSYM_F_BIN       = 1 << 4
# MSYM_F_PUNCT     = 1 << 5

F_NONE = 0
F_STRETCHY = 1
F_SYMMETRIC = 2
F_LARGEOP = 4
F_REL = 8
F_BIN = 16
F_PUNCT = 32
F_FENCE = F_STRETCHY | F_SYMMETRIC

SYMBOLS: dict[str, tuple[str, str, int]] = {}


def add(name: str, text: str, kind: str, flags: int = 0) -> None:
    SYMBOLS[name] = (text, kind, flags)


# ---- Greek lowercase (italic <mi>) ----
for name, cp in [
    ("alpha", 0x03B1), ("beta", 0x03B2), ("gamma", 0x03B3), ("delta", 0x03B4),
    ("epsilon", 0x03F5), ("varepsilon", 0x03B5), ("zeta", 0x03B6), ("eta", 0x03B7),
    ("theta", 0x03B8), ("vartheta", 0x03D1), ("iota", 0x03B9), ("kappa", 0x03BA),
    ("varkappa", 0x03F0), ("lambda", 0x03BB), ("mu", 0x03BC), ("nu", 0x03BD),
    ("xi", 0x03BE), ("omicron", 0x03BF), ("pi", 0x03C0), ("varpi", 0x03D6),
    ("rho", 0x03C1), ("varrho", 0x03F1), ("sigma", 0x03C3), ("varsigma", 0x03C2),
    ("tau", 0x03C4), ("upsilon", 0x03C5), ("phi", 0x03D5), ("varphi", 0x03C6),
    ("chi", 0x03C7), ("psi", 0x03C8), ("omega", 0x03C9), ("digamma", 0x03DD),
]:
    add(name, chr(cp), "MSYM_MI")

# ---- Greek uppercase (upright <mi mathvariant="normal">) ----
for name, cp in [
    ("Alpha", 0x0391), ("Beta", 0x0392), ("Gamma", 0x0393), ("Delta", 0x0394),
    ("Epsilon", 0x0395), ("Zeta", 0x0396), ("Eta", 0x0397), ("Theta", 0x0398),
    ("Iota", 0x0399), ("Kappa", 0x039A), ("Lambda", 0x039B), ("Mu", 0x039C),
    ("Nu", 0x039D), ("Xi", 0x039E), ("Omicron", 0x039F), ("Pi", 0x03A0),
    ("Rho", 0x03A1), ("Sigma", 0x03A3), ("Tau", 0x03A4), ("Upsilon", 0x03A5),
    ("Phi", 0x03A6), ("Chi", 0x03A7), ("Psi", 0x03A8), ("Omega", 0x03A9),
]:
    add(name, chr(cp), "MSYM_MI_NORMAL")

# ---- Italic uppercase Greek (\varGamma etc.) ----
for name, cp in [
    ("varGamma", 0x1D6E4), ("varDelta", 0x1D6E5), ("varTheta", 0x1D6E9),
    ("varLambda", 0x1D6EC), ("varXi", 0x1D6EF), ("varPi", 0x1D6F1),
    ("varSigma", 0x1D6F4), ("varUpsilon", 0x1D6F6), ("varPhi", 0x1D6F7),
    ("varPsi", 0x1D6F9), ("varOmega", 0x1D6FA),
]:
    add(name, chr(cp), "MSYM_MI")

# ---- Letter-like & misc identifiers ----
for name, cp in [
    ("imath", 0x0131), ("jmath", 0x0237), ("ell", 0x2113), ("wp", 0x2118),
    ("hbar", 0x210F), ("hslash", 0x210F), ("partial", 0x2202),
    ("eth", 0x00F0),
]:
    add(name, chr(cp), "MSYM_MI")

for name, cp in [
    ("infty", 0x221E), ("aleph", 0x2135), ("beth", 0x2136), ("gimel", 0x2137),
    ("daleth", 0x2138), ("Re", 0x211C), ("Im", 0x2111), ("mho", 0x2127),
    ("nabla", 0x2207), ("emptyset", 0x2205), ("varnothing", 0x2205),
    ("Finv", 0x2132), ("Game", 0x2141), ("Bbbk", 0x1D55C),
    ("AA", 0x00C5), ("O", 0x00D8), ("o", 0x00F8), ("ae", 0x00E6),
    ("AE", 0x00C6), ("oe", 0x0153), ("OE", 0x0152), ("ss", 0x00DF),
    ("L", 0x0141), ("l", 0x0142), ("i", 0x0131), ("j", 0x0237),
]:
    add(name, chr(cp), "MSYM_MI_NORMAL")

# ---- Binary operators ----
for name, cp in [
    ("pm", 0x00B1), ("mp", 0x2213), ("times", 0x00D7), ("div", 0x00F7),
    ("cdot", 0x22C5), ("cdotp", 0x22C5), ("centerdot", 0x22C5),
    ("ast", 0x2217), ("star", 0x22C6), ("circ", 0x2218), ("bullet", 0x2219),
    ("oplus", 0x2295), ("ominus", 0x2296), ("otimes", 0x2297),
    ("oslash", 0x2298), ("odot", 0x2299), ("bigcirc", 0x25EF),
    ("cup", 0x222A), ("cap", 0x2229), ("Cup", 0x22D3), ("Cap", 0x22D2),
    ("doublecup", 0x22D3), ("doublecap", 0x22D2),
    ("uplus", 0x228E), ("sqcap", 0x2293), ("sqcup", 0x2294),
    ("vee", 0x2228), ("lor", 0x2228), ("wedge", 0x2227), ("land", 0x2227),
    ("setminus", 0x2216), ("smallsetminus", 0x2216), ("wr", 0x2240),
    ("diamond", 0x22C4), ("bigtriangleup", 0x25B3), ("bigtriangledown", 0x25BD),
    ("triangleleft", 0x25C3), ("triangleright", 0x25B9),
    ("lhd", 0x22B2), ("rhd", 0x22B3), ("unlhd", 0x22B4), ("unrhd", 0x22B5),
    ("amalg", 0x2A3F), ("dagger", 0x2020), ("dag", 0x2020),
    ("ddagger", 0x2021), ("ddag", 0x2021),
    ("boxplus", 0x229E), ("boxminus", 0x229F), ("boxtimes", 0x22A0),
    ("boxdot", 0x22A1), ("dotplus", 0x2214), ("divideontimes", 0x22C7),
    ("ltimes", 0x22C9), ("rtimes", 0x22CA), ("leftthreetimes", 0x22CB),
    ("rightthreetimes", 0x22CC), ("curlyvee", 0x22CE), ("curlywedge", 0x22CF),
    ("barwedge", 0x22BC), ("veebar", 0x22BB), ("doublebarwedge", 0x2A5E),
    ("circledast", 0x229B), ("circledcirc", 0x229A), ("circleddash", 0x229D),
    ("intercal", 0x22BA), ("And", 0x0026), ("plus", 0x002B),
    ("minus", 0x2212), ("slash", 0x002F),
]:
    add(name, chr(cp), "MSYM_MO", F_BIN)

# ---- Relations ----
for name, cp in [
    ("le", 0x2264), ("leq", 0x2264), ("leqslant", 0x2A7D), ("leqq", 0x2266),
    ("ge", 0x2265), ("geq", 0x2265), ("geqslant", 0x2A7E), ("geqq", 0x2267),
    ("ne", 0x2260), ("neq", 0x2260), ("equiv", 0x2261), ("approx", 0x2248),
    ("thickapprox", 0x2248), ("approxeq", 0x224A), ("cong", 0x2245),
    ("sim", 0x223C), ("thicksim", 0x223C), ("simeq", 0x2243),
    ("backsim", 0x223D), ("backsimeq", 0x22CD), ("asymp", 0x224D),
    ("propto", 0x221D), ("varpropto", 0x221D),
    ("prec", 0x227A), ("preceq", 0x2AAF), ("preccurlyeq", 0x227C),
    ("precsim", 0x227E), ("precapprox", 0x2AB7), ("curlyeqprec", 0x22DE),
    ("succ", 0x227B), ("succeq", 0x2AB0), ("succcurlyeq", 0x227D),
    ("succsim", 0x227F), ("succapprox", 0x2AB8), ("curlyeqsucc", 0x22DF),
    ("ll", 0x226A), ("lll", 0x22D8), ("llless", 0x22D8),
    ("gg", 0x226B), ("ggg", 0x22D9), ("gggtr", 0x22D9),
    ("subset", 0x2282), ("supset", 0x2283), ("subseteq", 0x2286),
    ("supseteq", 0x2287), ("subseteqq", 0x2AC5), ("supseteqq", 0x2AC6),
    ("Subset", 0x22D0), ("Supset", 0x22D1),
    ("subsetneq", 0x228A), ("supsetneq", 0x228B), ("varsubsetneq", 0x228A),
    ("varsupsetneq", 0x228B), ("subsetneqq", 0x2ACB), ("supsetneqq", 0x2ACC),
    ("varsubsetneqq", 0x2ACB), ("varsupsetneqq", 0x2ACC),
    ("backepsilon", 0x03F6),
    ("nsubseteq", 0x2288), ("nsupseteq", 0x2289), ("nsubseteqq", 0x2288),
    ("nsupseteqq", 0x2289),
    ("sqsubset", 0x228F), ("sqsupset", 0x2290), ("sqsubseteq", 0x2291),
    ("sqsupseteq", 0x2292),
    ("in", 0x2208), ("ni", 0x220B), ("owns", 0x220B), ("notin", 0x2209),
    ("vdash", 0x22A2), ("dashv", 0x22A3), ("models", 0x22A7),
    ("vDash", 0x22A8), ("Vdash", 0x22A9), ("Vvdash", 0x22AA),
    ("nvdash", 0x22AC), ("nvDash", 0x22AD), ("nVdash", 0x22AE),
    ("nVDash", 0x22AF),
    ("perp", 0x22A5), ("parallel", 0x2225), ("nparallel", 0x2226),
    ("shortparallel", 0x2225), ("nshortparallel", 0x2226),
    ("mid", 0x2223), ("nmid", 0x2224), ("shortmid", 0x2223),
    ("nshortmid", 0x2224), ("divides", 0x2223),
    ("bowtie", 0x22C8), ("Join", 0x22C8), ("smile", 0x2323), ("frown", 0x2322),
    ("smallsmile", 0x2323), ("smallfrown", 0x2322),
    ("doteq", 0x2250), ("doteqdot", 0x2251), ("Doteq", 0x2251),
    ("fallingdotseq", 0x2252), ("risingdotseq", 0x2253),
    ("triangleq", 0x225C), ("circeq", 0x2257), ("eqcirc", 0x2256),
    ("bumpeq", 0x224F), ("Bumpeq", 0x224E), ("eqsim", 0x2242),
    ("coloneq", 0x2254), ("coloneqq", 0x2254), ("eqcolon", 0x2255),
    ("eqqcolon", 0x2255), ("Colon", 0x2237), ("dblcolon", 0x2237),
    ("ratio", 0x2236),
    ("lesssim", 0x2272), ("gtrsim", 0x2273), ("lessapprox", 0x2A85),
    ("gtrapprox", 0x2A86), ("lessdot", 0x22D6), ("gtrdot", 0x22D7),
    ("lessgtr", 0x2276), ("gtrless", 0x2277), ("lesseqgtr", 0x22DA),
    ("gtreqless", 0x22DB), ("lesseqqgtr", 0x2A8B), ("gtreqqless", 0x2A8C),
    ("eqslantless", 0x2A95), ("eqslantgtr", 0x2A96),
    ("nless", 0x226E), ("ngtr", 0x226F), ("nleq", 0x2270), ("ngeq", 0x2271),
    ("nleqslant", 0x2270), ("ngeqslant", 0x2271), ("nleqq", 0x2270),
    ("ngeqq", 0x2271), ("lneq", 0x2A87), ("gneq", 0x2A88),
    ("lneqq", 0x2268), ("gneqq", 0x2269), ("lvertneqq", 0x2268),
    ("gvertneqq", 0x2269), ("lnsim", 0x22E6), ("gnsim", 0x22E7),
    ("lnapprox", 0x2A89), ("gnapprox", 0x2A8A),
    ("ncong", 0x2247), ("nsim", 0x2241), ("nprec", 0x2280), ("nsucc", 0x2281),
    ("npreceq", 0x22E0), ("nsucceq", 0x22E1), ("precneqq", 0x2AB5),
    ("succneqq", 0x2AB6), ("precnsim", 0x22E8), ("succnsim", 0x22E9),
    ("precnapprox", 0x2AB9), ("succnapprox", 0x2ABA),
    ("vartriangleleft", 0x22B2), ("vartriangleright", 0x22B3),
    ("trianglelefteq", 0x22B4), ("trianglerighteq", 0x22B5),
    ("ntriangleleft", 0x22EA), ("ntriangleright", 0x22EB),
    ("ntrianglelefteq", 0x22EC), ("ntrianglerighteq", 0x22ED),
    ("between", 0x226C), ("pitchfork", 0x22D4), ("therefore", 0x2234),
    ("because", 0x2235), ("lt", 0x003C), ("gt", 0x003E), ("eq", 0x003D),
]:
    add(name, chr(cp), "MSYM_MO", F_REL)

# ---- Arrows ----
for name, cp in [
    ("leftarrow", 0x2190), ("gets", 0x2190), ("rightarrow", 0x2192),
    ("to", 0x2192), ("leftrightarrow", 0x2194),
    ("Leftarrow", 0x21D0), ("Rightarrow", 0x21D2), ("Leftrightarrow", 0x21D4),
    ("longleftarrow", 0x27F5), ("longrightarrow", 0x27F6),
    ("longleftrightarrow", 0x27F7),
    ("Longleftarrow", 0x27F8), ("Longrightarrow", 0x27F9),
    ("Longleftrightarrow", 0x27FA),
    ("iff", 0x27FA), ("implies", 0x27F9), ("impliedby", 0x27F8),
    ("mapsto", 0x21A6), ("longmapsto", 0x27FC),
    ("hookleftarrow", 0x21A9), ("hookrightarrow", 0x21AA),
    ("leftharpoonup", 0x21BC), ("leftharpoondown", 0x21BD),
    ("rightharpoonup", 0x21C0), ("rightharpoondown", 0x21C1),
    ("rightleftharpoons", 0x21CC), ("leftrightharpoons", 0x21CB),
    ("nearrow", 0x2197), ("searrow", 0x2198), ("swarrow", 0x2199),
    ("nwarrow", 0x2196),
    ("leadsto", 0x21DD), ("rightsquigarrow", 0x21DD),
    ("leftrightsquigarrow", 0x21AD),
    ("twoheadrightarrow", 0x21A0), ("twoheadleftarrow", 0x219E),
    ("rightarrowtail", 0x21A3), ("leftarrowtail", 0x21A2),
    ("looparrowleft", 0x21AB), ("looparrowright", 0x21AC),
    ("curvearrowleft", 0x21B6), ("curvearrowright", 0x21B7),
    ("circlearrowleft", 0x21BA), ("circlearrowright", 0x21BB),
    ("Lsh", 0x21B0), ("Rsh", 0x21B1),
    ("upuparrows", 0x21C8), ("downdownarrows", 0x21CA),
    ("rightrightarrows", 0x21C9), ("leftleftarrows", 0x21C7),
    ("rightleftarrows", 0x21C4), ("leftrightarrows", 0x21C6),
    ("Lleftarrow", 0x21DA), ("Rrightarrow", 0x21DB),
    ("dashrightarrow", 0x21E2), ("dashleftarrow", 0x21E0),
    ("dashedrightarrow", 0x21E2), ("dashedleftarrow", 0x21E0),
    ("multimap", 0x22B8),
    ("nleftarrow", 0x219A), ("nrightarrow", 0x219B),
    ("nLeftarrow", 0x21CD), ("nRightarrow", 0x21CF),
    ("nleftrightarrow", 0x21AE), ("nLeftrightarrow", 0x21CE),
    ("restriction", 0x21BE), ("upharpoonright", 0x21BE),
    ("upharpoonleft", 0x21BF), ("downharpoonright", 0x21C2),
    ("downharpoonleft", 0x21C3),
]:
    add(name, chr(cp), "MSYM_MO", F_REL | F_STRETCHY)

# Vertical arrows (can also act as delimiters)
for name, cp in [
    ("uparrow", 0x2191), ("downarrow", 0x2193), ("updownarrow", 0x2195),
    ("Uparrow", 0x21D1), ("Downarrow", 0x21D3), ("Updownarrow", 0x21D5),
]:
    add(name, chr(cp), "MSYM_MO", F_REL | F_STRETCHY | F_SYMMETRIC)

# ---- Big operators (movablelimits=true) ----
for name, cp in [
    ("sum", 0x2211), ("prod", 0x220F), ("coprod", 0x2210),
    ("bigcup", 0x22C3), ("bigcap", 0x22C2), ("bigsqcup", 0x2A06),
    ("bigvee", 0x22C1), ("bigwedge", 0x22C0), ("bigoplus", 0x2A01),
    ("bigotimes", 0x2A02), ("bigodot", 0x2A00), ("biguplus", 0x2A04),
]:
    add(name, chr(cp), "MSYM_MO_BIGOP", F_LARGEOP | F_SYMMETRIC)

# ---- Integrals (movablelimits=false) ----
for name, cp in [
    ("int", 0x222B), ("intop", 0x222B), ("iint", 0x222C), ("iiint", 0x222D),
    ("iiiint", 0x2A0C), ("oint", 0x222E), ("ointop", 0x222E), ("oiint", 0x222F),
    ("oiiint", 0x2230), ("smallint", 0x222B),
]:
    add(name, chr(cp), "MSYM_MO_INT", F_LARGEOP | F_SYMMETRIC)

add("idotsint", "\u222B\u22EF\u222B", "MSYM_MO_INT", F_LARGEOP)

# ---- Delimiters & Fences ----
for name, cp in [
    ("lbrace", 0x007B), ("{", 0x007B), ("lbrack", 0x005B),
    ("langle", 0x27E8), ("lfloor", 0x230A), ("lceil", 0x2308),
    ("lvert", 0x007C), ("lVert", 0x2016),
    ("ulcorner", 0x231C), ("llcorner", 0x231E),
    ("lgroup", 0x27EE), ("lmoustache", 0x23B0), ("llbracket", 0x27E6),
    ("lparen", 0x0028),
]:
    add(name, chr(cp), "MSYM_MO_OPEN", F_FENCE)

for name, cp in [
    ("rbrace", 0x007D), ("}", 0x007D), ("rbrack", 0x005D),
    ("rangle", 0x27E9), ("rfloor", 0x230B), ("rceil", 0x2309),
    ("rvert", 0x007C), ("rVert", 0x2016),
    ("urcorner", 0x231D), ("lrcorner", 0x231F),
    ("rgroup", 0x27EF), ("rmoustache", 0x23B1), ("rrbracket", 0x27E7),
    ("rparen", 0x0029),
]:
    add(name, chr(cp), "MSYM_MO_CLOSE", F_FENCE)

for name, cp in [
    ("vert", 0x007C), ("|", 0x2016), ("Vert", 0x2016),
    ("arrowvert", 0x23D0), ("Arrowvert", 0x2016),
    ("backslash", 0x005C), ("bracevert", 0x23AA),
]:
    add(name, chr(cp), "MSYM_MO", F_FENCE)

# ---- Named functions (no movable limits) ----
for name in [
    "arccos", "arcsin", "arctan", "arctg", "arg", "cos", "cosh", "cot", "coth",
    "csc", "deg", "dim", "exp", "hom", "ker", "lg", "ln", "log",
    "sec", "sin", "sinh", "tan", "tanh", "sgn", "arccot", "arcsec",
    "arccsc", "sech", "csch", "tg", "ctg",
]:
    add(name, name, "MSYM_OP")

# ---- Named functions (with movable limits) ----
for name, label in [
    ("det", "det"), ("gcd", "gcd"), ("inf", "inf"), ("lim", "lim"),
    ("liminf", "lim\u2009inf"), ("limsup", "lim\u2009sup"),
    ("max", "max"), ("min", "min"), ("Pr", "Pr"), ("sup", "sup"),
    ("argmax", "arg\u2009max"), ("argmin", "arg\u2009min"),
    ("injlim", "inj\u2009lim"), ("projlim", "proj\u2009lim"),
    ("varlimsup", "lim"), ("varliminf", "lim"),
    ("varinjlim", "lim"), ("varprojlim", "lim"),
]:
    add(name, label, "MSYM_OP_LIMITS")

# ---- Dots & punctuation ----
for name, cp in [
    ("dots", 0x2026), ("ldots", 0x2026), ("dotsc", 0x2026), ("dotso", 0x2026),
    ("cdots", 0x22EF), ("dotsb", 0x22EF), ("dotsi", 0x22EF), ("dotsm", 0x22EF),
    ("vdots", 0x22EE), ("ddots", 0x22F1), ("iddots", 0x22F0),
    ("colon", 0x003A), ("ldotp", 0x002E),
]:
    add(name, chr(cp), "MSYM_MO", F_PUNCT)

# ---- Misc math symbols ----
for name, cp in [
    ("forall", 0x2200), ("exists", 0x2203), ("nexists", 0x2204),
    ("neg", 0x00AC), ("lnot", 0x00AC),
    ("top", 0x22A4), ("bot", 0x22A5),
    ("prime", 0x2032), ("backprime", 0x2035),
    ("angle", 0x2220), ("measuredangle", 0x2221), ("sphericalangle", 0x2222),
    ("triangle", 0x25B3), ("vartriangle", 0x25B3), ("triangledown", 0x25BD),
    ("blacktriangle", 0x25B4), ("blacktriangledown", 0x25BE),
    ("blacktriangleleft", 0x25C2), ("blacktriangleright", 0x25B8),
    ("square", 0x25A1), ("Box", 0x25A1), ("blacksquare", 0x25A0),
    ("lozenge", 0x25CA), ("Diamond", 0x25CA), ("blacklozenge", 0x29EB),
    ("clubsuit", 0x2663), ("diamondsuit", 0x2662), ("heartsuit", 0x2661),
    ("spadesuit", 0x2660), ("flat", 0x266D), ("natural", 0x266E),
    ("sharp", 0x266F), ("surd", 0x221A),
    ("checkmark", 0x2713), ("circledR", 0x00AE), ("circledS", 0x24C8),
    ("yen", 0x00A5), ("maltese", 0x2720), ("complement", 0x2201),
    ("diagup", 0x2571), ("diagdown", 0x2572), ("bigstar", 0x2605),
    ("sphericalangle", 0x2222), ("angle", 0x2220),
    ("degree", 0x00B0), ("celsius", 0x2103), ("ohm", 0x2126),
    ("micro", 0x00B5), ("perthousand", 0x2030), ("euro", 0x20AC),
    ("pounds", 0x00A3), ("mathsterling", 0x00A3), ("S", 0x00A7),
    ("P", 0x00B6), ("copyright", 0x00A9), ("textregistered", 0x00AE),
    ("texttrademark", 0x2122), ("textdagger", 0x2020), ("textddagger", 0x2021),
    ("textellipsis", 0x2026), ("textendash", 0x2013), ("textemdash", 0x2014),
    ("textasciitilde", 0x007E), ("textasciicircum", 0x005E),
    ("textbackslash", 0x005C), ("textbar", 0x007C), ("textless", 0x003C),
    ("textgreater", 0x003E), ("textunderscore", 0x005F),
    ("textbraceleft", 0x007B), ("textbraceright", 0x007D),
    ("textdollar", 0x0024), ("textquotedblleft", 0x201C),
    ("textquotedblright", 0x201D), ("textquoteleft", 0x2018),
    ("textquoteright", 0x2019), ("lq", 0x2018), ("rq", 0x2019),
    ("mathdollar", 0x0024), ("mathparagraph", 0x00B6), ("mathsection", 0x00A7),
    ("mathunderscore", 0x005F),
    ("%", 0x0025), ("$", 0x0024), ("#", 0x0023), ("&", 0x0026), ("_", 0x005F),
    ("*", 0x00D7),
]:
    add(name, chr(cp), "MSYM_MO")

add("TeX", "TeX", "MSYM_MI_NORMAL")
add("LaTeX", "LaTeX", "MSYM_MI_NORMAL")

# ---- Accents (non-stretchy unless wide*) ----
for name, cp in [
    ("hat", 0x005E), ("check", 0x02C7), ("tilde", 0x007E),
    ("acute", 0x00B4), ("grave", 0x0060), ("dot", 0x02D9),
    ("ddot", 0x00A8), ("dddot", 0x20DB), ("ddddot", 0x20DC),
    ("breve", 0x02D8), ("bar", 0x00AF), ("vec", 0x2192),
    ("mathring", 0x02DA),
]:
    add(name, chr(cp), "MSYM_ACCENT", F_NONE)

for name, cp in [
    ("widehat", 0x005E), ("widetilde", 0x007E), ("widecheck", 0x02C7),
]:
    add(name, chr(cp), "MSYM_ACCENT", F_STRETCHY)

# ---- Spaces ----
for name, em in [
    (",", "0.167em"),
    ("thinspace", "0.167em"),
    (":", "0.222em"),
    (">", "0.222em"),
    ("medspace", "0.222em"),
    (";", "0.278em"),
    ("thickspace", "0.278em"),
    ("!", "-0.167em"),
    ("negthinspace", "-0.167em"),
    ("negmedspace", "-0.222em"),
    ("negthickspace", "-0.278em"),
    (" ", "0.25em"),
    ("enspace", "0.5em"),
    ("quad", "1em"),
    ("qquad", "2em"),
    ("enskip", "0.5em"),
    ("space", "0.25em"),
    ("nbsp", "0.25em"),
    ("nobreakspace", "0.25em"),
]:
    add(name, em, "MSYM_SPACE")


# ---- \not negation table ----
NOT_TABLE = sorted([
    ("=", "\u2260"),
    ("<", "\u226E"),
    (">", "\u226F"),
    ("\u2208", "\u2209"),  # in -> notin
    ("\u220B", "\u220C"),  # ni -> notni
    ("\u2282", "\u2284"),  # subset -> nsubset
    ("\u2283", "\u2285"),  # supset -> nsupset
    ("\u2286", "\u2288"),  # subseteq -> nsubseteq
    ("\u2287", "\u2289"),  # supseteq -> nsupseteq
    ("\u2261", "\u2262"),  # equiv -> nequiv
    ("\u223C", "\u2241"),  # sim -> nsim
    ("\u2243", "\u2244"),  # simeq -> nsimeq
    ("\u2245", "\u2247"),  # cong -> ncong
    ("\u2248", "\u2249"),  # approx -> napprox
    ("\u224D", "\u226D"),  # asymp -> nasymp
    ("\u2264", "\u2270"),  # leq -> nleq
    ("\u2265", "\u2271"),  # geq -> ngeq
    ("\u227A", "\u2280"),  # prec -> nprec
    ("\u227B", "\u2281"),  # succ -> nsucc
    ("\u2AAF", "\u22E0"),  # preceq -> npreceq
    ("\u2AB0", "\u22E1"),  # succeq -> nsucceq
    ("\u2223", "\u2224"),  # mid -> nmid
    ("\u2225", "\u2226"),  # parallel -> nparallel
    ("\u22A2", "\u22AC"),  # vdash -> nvdash
    ("\u22A8", "\u22AD"),  # vDash -> nvDash
    ("\u22A9", "\u22AE"),  # Vdash -> nVdash
    ("\u2190", "\u219A"),  # leftarrow
    ("\u2192", "\u219B"),  # rightarrow
    ("\u2194", "\u21AE"),  # leftrightarrow
    ("\u21D0", "\u21CD"),  # Leftarrow
    ("\u21D2", "\u21CF"),  # Rightarrow
    ("\u21D4", "\u21CE"),  # Leftrightarrow
    ("\u2203", "\u2204"),  # exists -> nexists
    ("\u2291", "\u22E2"),  # sqsubseteq
    ("\u2292", "\u22E3"),  # sqsupseteq
    ("\u22B2", "\u22EA"),  # triangleleft
    ("\u22B3", "\u22EB"),  # triangleright
    ("\u22B4", "\u22EC"),  # trianglelefteq
    ("\u22B5", "\u22ED"),  # trianglerighteq
])

# ---- Safe CSS / xcolor color table (lowercase key -> safe CSS value) ----
COLORS = sorted([
    ("aqua", "aqua"),
    ("black", "black"),
    ("blue", "blue"),
    ("brown", "#8b4513"),
    ("crimson", "crimson"),
    ("cyan", "cyan"),
    ("darkblue", "darkblue"),
    ("darkcyan", "darkcyan"),
    ("darkgray", "darkgray"),
    ("darkgreen", "darkgreen"),
    ("darkmagenta", "darkmagenta"),
    ("darkorange", "darkorange"),
    ("darkred", "darkred"),
    ("darkviolet", "darkviolet"),
    ("forestgreen", "forestgreen"),
    ("fuchsia", "fuchsia"),
    ("gold", "gold"),
    ("gray", "gray"),
    ("green", "green"),
    ("grey", "grey"),
    ("indigo", "indigo"),
    ("ivory", "ivory"),
    ("khaki", "khaki"),
    ("lavender", "lavender"),
    ("lightblue", "lightblue"),
    ("lightgray", "lightgray"),
    ("lightgreen", "lightgreen"),
    ("lightyellow", "lightyellow"),
    ("lime", "lime"),
    ("magenta", "magenta"),
    ("maroon", "maroon"),
    ("midnightblue", "midnightblue"),
    ("navy", "navy"),
    ("olive", "olive"),
    ("orange", "orange"),
    ("orchid", "orchid"),
    ("pink", "pink"),
    ("plum", "plum"),
    ("purple", "purple"),
    ("red", "red"),
    ("royalblue", "royalblue"),
    ("salmon", "salmon"),
    ("seagreen", "seagreen"),
    ("silver", "silver"),
    ("skyblue", "skyblue"),
    ("slateblue", "slateblue"),
    ("slategray", "slategray"),
    ("steelblue", "steelblue"),
    ("tan", "tan"),
    ("teal", "teal"),
    ("thistle", "thistle"),
    ("tomato", "tomato"),
    ("turquoise", "turquoise"),
    ("violet", "violet"),
    ("wheat", "wheat"),
    ("white", "white"),
    ("yellow", "yellow"),
    ("yellowgreen", "yellowgreen"),
])


def c_str(s: str) -> str:
    out = ['"']
    for b in s.encode("utf-8"):
        if b == ord('"'):
            out.append('\\"')
        elif b == ord("\\"):
            out.append("\\\\")
        elif 0x20 <= b < 0x7F:
            out.append(chr(b))
        else:
            out.append(f"\\x{b:02X}")
    out.append('"')
    return "".join(out)


def main() -> None:
    lines = [
        "/* SPDX-License-Identifier: CC0-1.0 */",
        "/* Generated by scripts/gen_math_tables.py — do not edit by hand. */",
        "#pragma once",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "typedef enum : uint8_t {",
        "  MSYM_MI = 0,",
        "  MSYM_MI_NORMAL = 1,",
        "  MSYM_MO = 2,",
        "  MSYM_MO_BIGOP = 3,",
        "  MSYM_MO_INT = 4,",
        "  MSYM_MO_OPEN = 5,",
        "  MSYM_MO_CLOSE = 6,",
        "  MSYM_OP = 7,",
        "  MSYM_OP_LIMITS = 8,",
        "  MSYM_ACCENT = 9,",
        "  MSYM_SPACE = 10,",
        "} MathSymKind;",
        "",
        "enum : uint8_t {",
        "  MSYM_F_STRETCHY = 1 << 0,",
        "  MSYM_F_SYMMETRIC = 1 << 1,",
        "  MSYM_F_LARGEOP = 1 << 2,",
        "  MSYM_F_REL = 1 << 3,",
        "  MSYM_F_BIN = 1 << 4,",
        "  MSYM_F_PUNCT = 1 << 5,",
        "};",
        "",
        "typedef struct {",
        "  const char *name;",
        "  const char *utf8;",
        "  MathSymKind kind;",
        "  uint8_t flags;",
        "} MathSymEntry;",
        "",
        "static const MathSymEntry MATH_SYMBOLS[] = {",
    ]
    for name in sorted(SYMBOLS.keys()):
        text, kind, flags = SYMBOLS[name]
        lines.append(f"    {{{c_str(name)}, {c_str(text)}, {kind}, {flags}}},")
    lines.extend([
        "};",
        "static constexpr size_t MATH_SYMBOLS_COUNT =",
        "    sizeof(MATH_SYMBOLS) / sizeof(MATH_SYMBOLS[0]);",
        "",
        "typedef struct {",
        "  const char *base;",
        "  const char *negated;",
        "} MathNotEntry;",
        "",
        "static const MathNotEntry MATH_NOT_TABLE[] = {",
    ])
    for base, neg in NOT_TABLE:
        lines.append(f"    {{{c_str(base)}, {c_str(neg)}}},")
    lines.extend([
        "};",
        "static constexpr size_t MATH_NOT_COUNT =",
        "    sizeof(MATH_NOT_TABLE) / sizeof(MATH_NOT_TABLE[0]);",
        "",
        "typedef struct {",
        "  const char *name;",
        "  const char *css;",
        "} MathColorEntry;",
        "",
        "static const MathColorEntry MATH_COLORS[] = {",
    ])
    for name, css in COLORS:
        lines.append(f"    {{{c_str(name)}, {c_str(css)}}},")
    lines.extend([
        "};",
        "static constexpr size_t MATH_COLORS_COUNT =",
        "    sizeof(MATH_COLORS) / sizeof(MATH_COLORS[0]);",
        "",
    ])
    out_path = Path("src/math_tables.h")
    out_path.write_text("\n".join(lines), encoding="utf-8")
    print(f"Wrote {out_path} ({len(SYMBOLS)} symbols, {len(NOT_TABLE)} not-pairs, {len(COLORS)} colors)")


if __name__ == "__main__":
    main()
