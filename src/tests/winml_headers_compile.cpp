#include "pch.h"

#if defined(_WIN64)
#include "winml_headers.h"

#include <type_traits>

static_assert(ORT_API_VERSION > 0);
static_assert(std::is_pointer_v<WinMLEpCatalogHandle>);
static_assert(std::is_class_v<Ort::Env>);
static_assert(std::is_class_v<Ort::Session>);
#endif
