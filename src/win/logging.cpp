#include "logging.h"

#include "common/utils.h"

namespace win_logging {
	void init(const char* app_name) {
		// Windows is the side that hosts the loader, so detection is allowed here. The file
		// is not kept: with MelonLoader present the plugin carries the records into
		// Latest.log instead.
		utils::init_logging(app_name, true, false);
	}
}