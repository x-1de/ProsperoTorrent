#pragma once
#include <cstddef>

struct PtAsset { const char* path; const char* type; const unsigned char* data; size_t size; };
extern const PtAsset pt_assets[];
extern const size_t pt_assets_count;
