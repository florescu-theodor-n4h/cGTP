/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "highlight.h"

#include <ctype.h>
#include <string.h>

#define F_NOCASE   0x01u
#define F_TRIPLE   0x02u
#define F_BACKTICK 0x04u
#define F_PREPROC  0x08u
#define F_DOLLAR   0x10u
#define F_JSONKEY  0x20u
#define F_DIFF     0x40u

struct cgtp_hl_lang {
	const char *names;        /* space separated, surrounded by spaces */
	const char *line_comment;
	const char *line_comment2;
	const char *block_open;
	const char *block_close;
	const char *keywords;     /* space separated, surrounded by spaces */
	const char *types;
	unsigned flags;
};

#define C_KEYWORDS \
	" if else for while do switch case default break continue return goto sizeof typedef" \
	" struct union enum static extern const volatile inline register auto restrict "
#define C_TYPES \
	" void char short int long float double signed unsigned bool size_t ssize_t" \
	" int8_t int16_t int32_t int64_t uint8_t uint8_t uint16_t uint32_t uint64_t FILE NULL true false "

static const cgtp_hl_lang languages[] = {
	{ " c h ", "//", NULL, "/*", "*/", C_KEYWORDS, C_TYPES, F_PREPROC },
	{ " cpp c++ cc cxx hpp hxx ", "//", NULL, "/*", "*/",
	  C_KEYWORDS " class namespace template typename public private protected virtual override"
	  " new delete this using try catch throw operator constexpr nullptr auto explicit noexcept ",
	  C_TYPES " string vector map set unique_ptr shared_ptr ", F_PREPROC },
	{ " java kotlin kt scala cs csharp swift dart ", "//", NULL, "/*", "*/",
	  " abstract as break case catch class const continue default do else enum extends final finally"
	  " for fun func if implements import in interface let new null object override package private"
	  " protected public return static super switch this throw throws try typealias val var void"
	  " when while where using namespace async await ",
	  " int long short byte char float double boolean bool string String Int Double Float Bool"
	  " Boolean Long List Map Set Object true false nil ", 0 },
	{ " js javascript jsx ts typescript tsx node ", "//", NULL, "/*", "*/",
	  " async await break case catch class const continue debugger default delete do else export"
	  " extends finally for from function if import in instanceof let new of return static super"
	  " switch this throw try typeof var void while with yield interface type enum implements"
	  " declare namespace readonly abstract as ",
	  " null undefined true false NaN Infinity number string boolean any unknown never object"
	  " Promise Array Map Set Date Error ", F_BACKTICK },
	{ " go golang ", "//", NULL, "/*", "*/",
	  " break case chan const continue default defer else fallthrough for func go goto if import"
	  " interface map package range return select struct switch type var ",
	  " bool byte complex64 complex128 error float32 float64 int int8 int16 int32 int64 rune string"
	  " uint uint8 uint16 uint32 uint64 uintptr true false iota nil ", F_BACKTICK },
	{ " rust rs ", "//", NULL, "/*", "*/",
	  " as async await break const continue crate dyn else enum extern fn for if impl in let loop"
	  " match mod move mut pub ref return self static struct super trait type unsafe use where while ",
	  " bool char f32 f64 i8 i16 i32 i64 i128 isize u8 u16 u32 u64 u128 usize str String Vec"
	  " Option Result Box Some None Ok Err true false Self ", 0 },
	{ " python py python3 ", "#", NULL, NULL, NULL,
	  " and as assert async await break class continue def del elif else except finally for from"
	  " global if import in is lambda nonlocal not or pass raise return try while with yield match case ",
	  " None True False self cls int str float bool list dict set tuple bytes object ", F_TRIPLE },
	{ " sh bash zsh shell console fish ", "#", NULL, NULL, NULL,
	  " if then else elif fi for while until do done case esac in function select return exit"
	  " break continue local export readonly unset source alias echo cd set shift trap eval exec ",
	  " true false ", F_DOLLAR },
	{ " ruby rb perl pl php ", "#", "//", "/*", "*/",
	  " alias and begin break case class def defined do else elsif end ensure for foreach function"
	  " if in module next nil not or redo rescue retry return self super then undef unless until"
	  " when while yield require my our use sub echo print ",
	  " true false nil null ", F_DOLLAR },
	{ " lua ", "--", NULL, "--[[", "]]",
	  " and break do else elseif end for function goto if in local not or repeat return then until while ",
	  " nil true false ", 0 },
	{ " sql mysql postgres postgresql sqlite psql ", "--", NULL, "/*", "*/",
	  " select from where insert into values update set delete create table drop alter add index"
	  " join inner left right outer on group by order having limit offset as and or not null is in"
	  " like between exists union all distinct primary key foreign references default constraint"
	  " unique begin commit rollback transaction view trigger case when then else end pragma ",
	  " int integer text real blob varchar char boolean date timestamp numeric float double ",
	  F_NOCASE },
	{ " json jsonc json5 ", NULL, NULL, NULL, NULL, " ", " true false null ", F_JSONKEY },
	{ " yaml yml toml ini conf cfg ", "#", NULL, NULL, NULL, " ", " true false null yes no on off ", 0 },
	{ " makefile make mk cmake meson ", "#", NULL, NULL, NULL,
	  " if else endif ifeq ifneq ifdef ifndef include define endef foreach function endfunction"
	  " project add_executable add_library target_link_libraries ", " true false ", F_DOLLAR },
	{ " diff patch ", NULL, NULL, NULL, NULL, " ", " ", F_DIFF },
	{ " html xml svg ", NULL, NULL, "<!--", "-->", " ", " ", 0 },
	{ " css scss less ", NULL, NULL, "/*", "*/",
	  " important media import keyframes font-face ", " none auto inherit initial ", 0 }
};

static int is_ident_start(unsigned char c)
{
	return isalpha(c) || c == '_';
}

static int is_ident_char(unsigned char c)
{
	return isalnum(c) || c == '_';
}

const cgtp_hl_lang *cgtp_hl_find(const char *name, size_t len)
{
	char key[40];
	size_t i;

	if (!name || len == 0 || len > 24)
		return NULL;
	key[0] = ' ';
	for (i = 0; i < len; i++)
		key[i + 1] = (char)tolower((unsigned char)name[i]);
	key[len + 1] = ' ';
	key[len + 2] = '\0';

	for (i = 0; i < sizeof languages / sizeof languages[0]; i++) {
		if (strstr(languages[i].names, key))
			return &languages[i];
	}
	return NULL;
}

static int word_in(const char *list, const char *word, size_t len, int nocase)
{
	char key[64];
	size_t i;

	if (len == 0 || len > 40)
		return 0;
	key[0] = ' ';
	for (i = 0; i < len; i++)
		key[i + 1] = nocase ? (char)tolower((unsigned char)word[i]) : word[i];
	key[len + 1] = ' ';
	key[len + 2] = '\0';
	return strstr(list, key) != NULL;
}

static void paint(uint8_t *classes, size_t from, size_t to, cgtp_hl_class cls)
{
	while (from < to)
		classes[from++] = (uint8_t)cls;
}

static int starts_with(const char *line, size_t len, size_t pos, const char *token)
{
	size_t n = token ? strlen(token) : 0;

	return n > 0 && pos + n <= len && memcmp(line + pos, token, n) == 0;
}

/* Returns the index just past a closing quote, or `from` when unterminated. */
static size_t scan_quoted(const char *line, size_t len, size_t from, char quote, int *closed)
{
	size_t i = from + 1;

	*closed = 0;
	while (i < len) {
		if (line[i] == '\\') {
			i += 2;
			continue;
		}
		if (line[i] == quote) {
			*closed = 1;
			return i + 1;
		}
		i++;
	}
	return len;
}

void cgtp_hl_line(const cgtp_hl_lang *lang, cgtp_hl_state *state,
                  const char *line, size_t len, uint8_t *classes)
{
	size_t i = 0;
	int nocase;

	memset(classes, CGTP_HL_NONE, len);
	if (!lang || !state)
		return;

	if (lang->flags & F_DIFF) {
		if (len > 0 && line[0] == '+' && !starts_with(line, len, 0, "+++"))
			paint(classes, 0, len, CGTP_HL_ADDED);
		else if (len > 0 && line[0] == '-' && !starts_with(line, len, 0, "---"))
			paint(classes, 0, len, CGTP_HL_REMOVED);
		else if (starts_with(line, len, 0, "@@") || starts_with(line, len, 0, "diff ") ||
		         starts_with(line, len, 0, "+++") || starts_with(line, len, 0, "---"))
			paint(classes, 0, len, CGTP_HL_KEYWORD);
		return;
	}

	nocase = (lang->flags & F_NOCASE) != 0;

	while (i < len) {
		unsigned char c = (unsigned char)line[i];

		if (state->in_block_comment) {
			size_t start = i;

			while (i < len && !starts_with(line, len, i, lang->block_close))
				i++;
			if (i < len) {
				i += strlen(lang->block_close);
				state->in_block_comment = 0;
			}
			paint(classes, start, i, CGTP_HL_COMMENT);
			continue;
		}
		if (state->in_triple_quote) {
			size_t start = i;
			char q = (char)state->in_triple_quote;

			while (i < len) {
				if (line[i] == '\\') {
					i += 2;
					continue;
				}
				if (i + 2 < len && line[i] == q && line[i + 1] == q && line[i + 2] == q) {
					i += 3;
					state->in_triple_quote = 0;
					break;
				}
				i++;
			}
			if (i > len)
				i = len;
			paint(classes, start, i, CGTP_HL_STRING);
			continue;
		}

		if (starts_with(line, len, i, lang->line_comment) ||
		    starts_with(line, len, i, lang->line_comment2)) {
			paint(classes, i, len, CGTP_HL_COMMENT);
			return;
		}
		if (starts_with(line, len, i, lang->block_open)) {
			size_t start = i;

			i += strlen(lang->block_open);
			state->in_block_comment = 1;
			paint(classes, start, i, CGTP_HL_COMMENT);
			continue;
		}

		if ((lang->flags & F_PREPROC) && c == '#') {
			size_t j = i + 1;
			size_t k;

			for (k = 0; k < i; k++) {
				if (!isspace((unsigned char)line[k]))
					break;
			}
			if (k == i) {
				while (j < len && isalpha((unsigned char)line[j]))
					j++;
				paint(classes, i, j, CGTP_HL_KEYWORD);
				i = j;
				continue;
			}
		}

		if ((lang->flags & F_TRIPLE) && (c == '"' || c == '\'') &&
		    i + 2 < len && line[i + 1] == (char)c && line[i + 2] == (char)c) {
			state->in_triple_quote = c;
			paint(classes, i, i + 3, CGTP_HL_STRING);
			i += 3;
			continue;
		}

		if (c == '"' || c == '\'' || (c == '`' && (lang->flags & F_BACKTICK))) {
			int closed;
			size_t end = scan_quoted(line, len, i, (char)c, &closed);

			if (closed || c == '"') {
				cgtp_hl_class cls = CGTP_HL_STRING;

				if ((lang->flags & F_JSONKEY) && closed) {
					size_t j = end;

					while (j < len && isspace((unsigned char)line[j]))
						j++;
					if (j < len && line[j] == ':')
						cls = CGTP_HL_TYPE;
				}
				paint(classes, i, end, cls);
				i = end;
				continue;
			}
			i++;
			continue;
		}

		if ((lang->flags & F_DOLLAR) && c == '$') {
			size_t j = i + 1;

			if (j < len && line[j] == '{') {
				while (j < len && line[j] != '}')
					j++;
				if (j < len)
					j++;
			} else {
				while (j < len && (is_ident_char((unsigned char)line[j]) || line[j] == '?'))
					j++;
			}
			paint(classes, i, j, CGTP_HL_TYPE);
			i = j > i ? j : i + 1;
			continue;
		}

		if (isdigit(c)) {
			size_t j = i;

			while (j < len && (isalnum((unsigned char)line[j]) || line[j] == '.' || line[j] == '_'))
				j++;
			paint(classes, i, j, CGTP_HL_NUMBER);
			i = j;
			continue;
		}

		if (is_ident_start(c)) {
			size_t j = i;

			while (j < len && is_ident_char((unsigned char)line[j]))
				j++;
			if (word_in(lang->keywords, line + i, j - i, nocase))
				paint(classes, i, j, CGTP_HL_KEYWORD);
			else if (word_in(lang->types, line + i, j - i, nocase))
				paint(classes, i, j, CGTP_HL_TYPE);
			i = j;
			continue;
		}
		i++;
	}
}
