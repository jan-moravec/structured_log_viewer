/**
 * @brief Keeps a settings store in step with other running instances of the program.
 *
 * All instances share one store. The classes that read and write it hold one QSettings for as long as the program runs,
 * so they have to ask for what another instance saved, and have to save their own values at once.
 */
#pragma once

class QSettings;

namespace logapp
{

/**
 * @brief Takes over what other instances saved, and makes own changes visible to them.
 *
 * Call it before reading and after writing. It is cheap enough for every read of a preference.
 *
 * @return The same store, so that a read can follow at once.
 */
QSettings &SyncStore(QSettings &store);

} // namespace logapp
