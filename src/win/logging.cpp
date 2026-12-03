#include "logging.h"

#include "common/utils.h"

namespace win_logging {
	void init(const char* app_name) {
		// The EOSSDK DLL is only ever loaded by a MelonLoader-hosted game, so the loader
		// is always allowed here.
		utils::init_logging(app_name, true);
	}
}