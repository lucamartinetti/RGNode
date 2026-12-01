// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RGNode (https://github.com/lucamartinetti/RGNode); the changes
// are in RGNode's git history.

#include "Persistence.h"

#include "Bytes.h"

namespace RNS { namespace Persistence {

	JsonDocument _document;
	Bytes _buffer(Type::Persistence::BUFFER_MAXSIZE);

} }
