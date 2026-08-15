#pragma once

#include <string>
#include <string_view>

// SGR colours for the stderr log. Every code is the empty string while colour
// is off, so call sites concatenate unconditionally and a redirected log stays
// byte-for-byte the plain text it always was.
namespace slop::ansi {

enum class Style {
    Dim,     // thinking, tool arguments: there to be skimmed, not read
    Grey,    // the [tag] gutter
    Red,     // errors, and the removed side of an edit
    Green,   // success, and the added side of an edit
    Yellow,  // warnings and questions
    Cyan,    // tool names
};

// Set once by main(). Off until then, which is what the unit tests get.
void set_enabled(bool on);
bool enabled();

// Whether stderr is a terminal that wants colour: a tty, TERM is not "dumb",
// and NO_COLOR is unset (https://no-color.org). FORCE_COLOR or CLICOLOR_FORCE
// replaces the tty test, which is how `2> >(less -R)` keeps its colours.
bool stderr_wants_colour();

// The escape sequence, or "" when colour is off.
std::string_view code(Style style);
std::string_view reset();

// text with the style around it, or text untouched when colour is off.
std::string paint(Style style, std::string_view text);

}  // namespace slop::ansi
