#include "Persistence.h"

#include "Bytes.h"

namespace RNS { namespace Persistence {

	JsonDocument _document;
	Bytes _buffer(Type::Persistence::BUFFER_MAXSIZE);

} }
