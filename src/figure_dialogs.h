#pragma once

// The boxes the figure opens (figures.cpp), Windows' own. Apart, so that the selftest can answer them. Text is UTF-8.

#include <string>

namespace custom::figures::dialogs {

void say(const std::string& title, const std::string& text, bool warning);
bool ask(const std::string& title, const std::string& text);            // OK / Cancel, Cancel is the default

// The file to import; "" = none was chosen. `kinds` names the kinds of file; `error`: the dialog could not be opened.
std::wstring pickPicture(const std::string& title, const std::string& kinds, unsigned long& error);

} // namespace custom::figures::dialogs
