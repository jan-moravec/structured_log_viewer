/**
 * @brief Loads the texts that depend on a number, so that the app says "1 error" and "2 errors".
 *
 * The texts in the code are English already, but tr with a number needs a translation to choose between singular and
 * plural. The file with these forms is part of the program, so it is the same in the app and in its tests.
 */
#pragma once

namespace logapp
{

/** @brief Installs the plural forms into the application object, which has to exist. Later calls do nothing. */
void InstallTranslations();

} // namespace logapp
