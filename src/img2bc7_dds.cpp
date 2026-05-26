// img2bc7_dds.cpp
//
// Image -> BC7 (.dds) converter using the bc7f real-time analytical encoder
// from Binomial LLC's Basis Universal transcoder module.
//
// The bc7f encoder lives in transcoder/basisu_transcoder.cpp inside the
// basist::bc7f namespace. It is currently an "internal" API and may change
// in future versions of Basis Universal.
//
// Input formats are auto-detected by stb_image from the file content (not the
// extension): PNG, JPEG, BMP, TGA, GIF, HDR, PIC, PNM (PPM/PGM).
// Note: JPEG is lossy, so for quality measurement prefer a lossless source.
//
// Usage:
//   img2bc7_dds <input> [output.dds] [options]
//
// Options:
//   -srgb         Tag the DDS as BC7_UNORM_SRGB (default: BC7_UNORM).
//   -quality N    0=fastest 1=fast 2=default 3=partially-analytical (default: 2).
//   -mips         Generate a full mipmap chain (box filter).
//   -noalpha      Force the RGB-only encoding path (alpha set to 255).
//   -keepalpha    Force the RGBA path even if every pixel is opaque.
//
// Alpha handling is automatic by default: an image with no alpha channel, or
// with a fully-opaque alpha channel, is encoded via the higher-quality RGB
// path; only an image with genuinely non-opaque pixels uses the RGBA path.
//
// This file is part of img2bc7_dds, distributed under the MIT License (see
// LICENSE).

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <string>
#include <algorithm>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

// Basis Universal transcoder. The public init function is here; the bc7f
// encoder API is declared in basisu_transcoder_internal.h.
#include <basisu_transcoder.h>
#include <basisu_transcoder_internal.h>

// ---------------------------------------------------------------------------
// DDS file format structures (DX10 header variant, needed for BC7).
// ---------------------------------------------------------------------------

#pragma pack(push, 1)
struct DDS_PIXELFORMAT
{
	uint32_t dwSize;
	uint32_t dwFlags;
	uint32_t dwFourCC;
	uint32_t dwRGBBitCount;
	uint32_t dwRBitMask;
	uint32_t dwGBitMask;
	uint32_t dwBBitMask;
	uint32_t dwABitMask;
};

struct DDS_HEADER
{
	uint32_t        dwSize;
	uint32_t        dwFlags;
	uint32_t        dwHeight;
	uint32_t        dwWidth;
	uint32_t        dwPitchOrLinearSize;
	uint32_t        dwDepth;
	uint32_t        dwMipMapCount;
	uint32_t        dwReserved1[11];
	DDS_PIXELFORMAT ddspf;
	uint32_t        dwCaps;
	uint32_t        dwCaps2;
	uint32_t        dwCaps3;
	uint32_t        dwCaps4;
	uint32_t        dwReserved2;
};

struct DDS_HEADER_DXT10
{
	uint32_t dxgiFormat;
	uint32_t resourceDimension;
	uint32_t miscFlag;
	uint32_t arraySize;
	uint32_t miscFlags2;
};
#pragma pack(pop)

// dwFlags
static const uint32_t DDSD_CAPS = 0x1;
static const uint32_t DDSD_HEIGHT = 0x2;
static const uint32_t DDSD_WIDTH = 0x4;
static const uint32_t DDSD_PIXELFORMAT = 0x1000;
static const uint32_t DDSD_MIPMAPCOUNT = 0x20000;
static const uint32_t DDSD_LINEARSIZE = 0x80000;

// ddspf.dwFlags
static const uint32_t DDPF_FOURCC = 0x4;

// dwCaps
static const uint32_t DDSCAPS_COMPLEX = 0x8;
static const uint32_t DDSCAPS_TEXTURE = 0x1000;
static const uint32_t DDSCAPS_MIPMAP = 0x400000;

// DXGI formats
static const uint32_t DXGI_FORMAT_BC7_UNORM = 98;
static const uint32_t DXGI_FORMAT_BC7_UNORM_SRGB = 99;

// D3D11_RESOURCE_DIMENSION_TEXTURE2D
static const uint32_t DDS_DIMENSION_TEXTURE2D = 3;

static uint32_t MakeFourCC(char a, char b, char c, char d)
{
	return (uint32_t)(uint8_t)a |
		((uint32_t)(uint8_t)b << 8) |
		((uint32_t)(uint8_t)c << 16) |
		((uint32_t)(uint8_t)d << 24);
}

// ---------------------------------------------------------------------------
// A simple RGBA8 image, plus a box-filter mipmap downsample.
// ---------------------------------------------------------------------------

struct Image
{
	int width = 0;
	int height = 0;
	std::vector<uint8_t> pixels; // RGBA8, width*height*4 bytes
};

static Image DownsampleBox(const Image& src)
{
	Image dst;
	dst.width = std::max(1, src.width / 2);
	dst.height = std::max(1, src.height / 2);
	dst.pixels.resize((size_t)dst.width * dst.height * 4);

	for (int y = 0; y < dst.height; ++y)
	{
		for (int x = 0; x < dst.width; ++x)
		{
			// Average a 2x2 footprint, clamped to source bounds.
			int x0 = std::min(x * 2, src.width - 1);
			int x1 = std::min(x * 2 + 1, src.width - 1);
			int y0 = std::min(y * 2, src.height - 1);
			int y1 = std::min(y * 2 + 1, src.height - 1);

			const uint8_t* p00 = &src.pixels[((size_t)y0 * src.width + x0) * 4];
			const uint8_t* p10 = &src.pixels[((size_t)y0 * src.width + x1) * 4];
			const uint8_t* p01 = &src.pixels[((size_t)y1 * src.width + x0) * 4];
			const uint8_t* p11 = &src.pixels[((size_t)y1 * src.width + x1) * 4];

			uint8_t* d = &dst.pixels[((size_t)y * dst.width + x) * 4];
			for (int c = 0; c < 4; ++c)
				d[c] = (uint8_t)((p00[c] + p10[c] + p01[c] + p11[c] + 2) / 4);
		}
	}
	return dst;
}

// ---------------------------------------------------------------------------
// Encode one RGBA8 image to a tightly packed array of BC7 blocks (16 bytes
// per 4x4 block). Images whose dimensions are not multiples of 4 are padded
// by clamping/replicating edge texels into the partial blocks.
// ---------------------------------------------------------------------------

static std::vector<uint8_t> EncodeBC7(const Image& img,
	uint32_t bc7f_flags,
	bool has_alpha)
{
	const int blocks_x = (img.width + 3) / 4;
	const int blocks_y = (img.height + 3) / 4;

	std::vector<uint8_t> out((size_t)blocks_x * blocks_y * 16);

	basist::color_rgba block_pixels[16];

	for (int by = 0; by < blocks_y; ++by)
	{
		for (int bx = 0; bx < blocks_x; ++bx)
		{
			// Gather a 4x4 block, clamping reads to the image edges so that
			// partial edge blocks are filled with replicated border texels.
			for (int ty = 0; ty < 4; ++ty)
			{
				int sy = std::min(by * 4 + ty, img.height - 1);
				for (int tx = 0; tx < 4; ++tx)
				{
					int sx = std::min(bx * 4 + tx, img.width - 1);
					const uint8_t* src = &img.pixels[((size_t)sy * img.width + sx) * 4];

					basist::color_rgba& c = block_pixels[ty * 4 + tx];
					c.r = src[0];
					c.g = src[1];
					c.b = src[2];
					c.a = has_alpha ? src[3] : 255;
				}
			}

			uint8_t* dst_block = &out[((size_t)by * blocks_x + bx) * 16];

			// bc7f entry point. fast_pack_bc7_auto_rgba inspects the block,
			// automatically selects the RGB or RGBA path, and emits one BC7
			// block. This is the analytical/predictive bc7f encoder.
			basist::bc7f::fast_pack_bc7_auto_rgba(dst_block, block_pixels, bc7f_flags);
		}
	}
	return out;
}

// ---------------------------------------------------------------------------
// Write a BC7 .dds file (DX10 header).
// ---------------------------------------------------------------------------

static bool WriteDDS(const char* path,
	int width, int height,
	bool srgb,
	const std::vector<std::vector<uint8_t>>& mip_data)
{
	FILE* f = fopen(path, "wb");
	if (!f)
	{
		fprintf(stderr, "Error: cannot open '%s' for writing.\n", path);
		return false;
	}

	const uint32_t magic = MakeFourCC('D', 'D', 'S', ' ');

	DDS_HEADER hdr;
	memset(&hdr, 0, sizeof(hdr));
	hdr.dwSize = sizeof(DDS_HEADER); // must be 124
	hdr.dwFlags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH |
		DDSD_PIXELFORMAT | DDSD_LINEARSIZE;
	hdr.dwHeight = (uint32_t)height;
	hdr.dwWidth = (uint32_t)width;
	// Linear size of the top mip: 16 bytes per 4x4 block.
	hdr.dwPitchOrLinearSize =
		(uint32_t)(((width + 3) / 4) * ((height + 3) / 4) * 16);
	hdr.dwDepth = 1;
	hdr.dwMipMapCount = (uint32_t)mip_data.size();

	hdr.ddspf.dwSize = sizeof(DDS_PIXELFORMAT); // must be 32
	hdr.ddspf.dwFlags = DDPF_FOURCC;
	hdr.ddspf.dwFourCC = MakeFourCC('D', 'X', '1', '0');

	hdr.dwCaps = DDSCAPS_TEXTURE;
	if (mip_data.size() > 1)
	{
		hdr.dwFlags |= DDSD_MIPMAPCOUNT;
		hdr.dwCaps |= DDSCAPS_COMPLEX | DDSCAPS_MIPMAP;
	}

	DDS_HEADER_DXT10 dx10;
	memset(&dx10, 0, sizeof(dx10));
	dx10.dxgiFormat = srgb ? DXGI_FORMAT_BC7_UNORM_SRGB
		: DXGI_FORMAT_BC7_UNORM;
	dx10.resourceDimension = DDS_DIMENSION_TEXTURE2D;
	dx10.miscFlag = 0;
	dx10.arraySize = 1;
	dx10.miscFlags2 = 0;

	bool ok = true;
	ok &= (fwrite(&magic, sizeof(magic), 1, f) == 1);
	ok &= (fwrite(&hdr, sizeof(hdr), 1, f) == 1);
	ok &= (fwrite(&dx10, sizeof(dx10), 1, f) == 1);
	for (const auto& mip : mip_data)
	{
		if (!mip.empty())
			ok &= (fwrite(mip.data(), 1, mip.size(), f) == mip.size());
	}

	fclose(f);
	if (!ok)
		fprintf(stderr, "Error: failed while writing '%s'.\n", path);
	return ok;
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

static void PrintUsage(const char* exe)
{
	printf("img2bc7_dds - image to BC7 (.dds) converter using the bc7f encoder\n\n");
	printf("Usage:\n");
	printf("  %s <input> [output.dds] [options]\n\n", exe);
	printf("Input formats (auto-detected by content, not extension):\n");
	printf("  PNG, JPEG, BMP, TGA, GIF, HDR, PIC, PNM (PPM/PGM)\n\n");
	printf("Options:\n");
	printf("  -srgb         Tag the DDS as BC7_UNORM_SRGB (default: BC7_UNORM).\n");
	printf("  -quality N    0=fastest 1=fast 2=default 3=partially-analytical.\n");
	printf("  -mips         Generate a full mipmap chain (box filter).\n");
	printf("  -noalpha      Force the RGB-only path (alpha forced to 255).\n");
	printf("  -keepalpha    Force the RGBA path even if every pixel is opaque.\n\n");
	printf("Alpha handling (default: automatic):\n");
	printf("  The source channel count and actual pixel data are inspected.\n");
	printf("  Images with no alpha channel, or with a fully-opaque alpha\n");
	printf("  channel, are encoded via the higher-quality RGB path.\n");
}

int main(int argc, char** argv)
{
	if (argc < 2)
	{
		PrintUsage(argv[0]);
		return 1;
	}

	std::string input_path;
	std::string output_path;
	bool srgb = false;
	bool gen_mips = false;
	bool force_noalpha = false;
	bool force_keepalpha = false;
	int  quality = 2;

	for (int i = 1; i < argc; ++i)
	{
		std::string a = argv[i];
		if (a == "-srgb")           srgb = true;
		else if (a == "-mips")      gen_mips = true;
		else if (a == "-noalpha")   force_noalpha = true;
		else if (a == "-keepalpha") force_keepalpha = true;
		else if (a == "-quality")
		{
			if (i + 1 >= argc) { fprintf(stderr, "Error: -quality needs a value.\n"); return 1; }
			quality = atoi(argv[++i]);
		}
		else if (!a.empty() && a[0] == '-')
		{
			fprintf(stderr, "Error: unknown option '%s'.\n", a.c_str());
			return 1;
		}
		else if (input_path.empty())  input_path = a;
		else if (output_path.empty()) output_path = a;
		else { fprintf(stderr, "Error: too many arguments.\n"); return 1; }
	}

	if (input_path.empty())
	{
		PrintUsage(argv[0]);
		return 1;
	}
	if (output_path.empty())
	{
		// Derive <input>.dds from the input filename.
		size_t dot = input_path.find_last_of('.');
		output_path = (dot == std::string::npos ? input_path
			: input_path.substr(0, dot)) + ".dds";
	}

	if (force_noalpha && force_keepalpha)
	{
		fprintf(stderr, "Error: -noalpha and -keepalpha cannot be used together.\n");
		return 1;
	}

	// Map the quality level to a bc7f flag set. See basisu_transcoder_internal.h
	// (namespace basist::bc7f) for the full meaning of each flag.
	uint32_t bc7f_flags;
	switch (quality)
	{
	case 0:  bc7f_flags = basist::bc7f::cPackBC7FlagDefaultFastest; break;
	case 1:  bc7f_flags = basist::bc7f::cPackBC7FlagDefaultFast;    break;
	case 2:  bc7f_flags = basist::bc7f::cPackBC7FlagDefault;        break;
	case 3:  bc7f_flags = basist::bc7f::cPackBC7FlagDefaultPartiallyAnalytical; break;
	default:
		fprintf(stderr, "Error: -quality must be 0..3.\n");
		return 1;
	}

	// Load the source image as RGBA8. stb_image auto-detects the format from
	// the file content (PNG/JPEG/BMP/TGA/GIF/HDR/PIC/PNM), so the file
	// extension does not matter. 'channels' reports the channel count of the
	// ORIGINAL image before the forced expansion to 4 channels.
	Image base;
	int channels = 0;
	uint8_t* data = stbi_load(input_path.c_str(), &base.width, &base.height,
		&channels, 4);
	if (!data)
	{
		fprintf(stderr, "Error: failed to load image '%s': %s\n",
			input_path.c_str(), stbi_failure_reason());
		return 1;
	}
	base.pixels.assign(data, data + (size_t)base.width * base.height * 4);
	stbi_image_free(data);

	// -----------------------------------------------------------------------
	// Automatic alpha handling.
	//
	//   - If the SOURCE image had fewer than 4 channels it has no alpha
	//     channel at all (e.g. JPEG, 24-bit BMP, grayscale) -> RGB path.
	//   - If it had 4 channels, scan the actual pixels: when every texel is
	//     fully opaque (alpha == 255) there is nothing for the alpha channel
	//     to encode, so the higher-quality RGB path is used anyway.
	//   - Only a 4-channel image with at least one non-opaque texel uses the
	//     RGBA path.
	//
	// -noalpha / -keepalpha override this automatic decision.
	// -----------------------------------------------------------------------
	bool source_has_alpha_channel = (channels >= 4);

	bool nonopaque_found = false;
	if (source_has_alpha_channel)
	{
		for (size_t i = 3; i < base.pixels.size(); i += 4)
		{
			if (base.pixels[i] != 255) { nonopaque_found = true; break; }
		}
	}

	bool has_alpha;
	const char* alpha_reason;
	if (force_noalpha)
	{
		has_alpha = false;
		alpha_reason = "RGB path (forced by -noalpha)";
	}
	else if (force_keepalpha)
	{
		has_alpha = true;
		alpha_reason = "RGBA path (forced by -keepalpha)";
	}
	else if (!source_has_alpha_channel)
	{
		has_alpha = false;
		alpha_reason = "RGB path (source has no alpha channel)";
	}
	else if (!nonopaque_found)
	{
		has_alpha = false;
		alpha_reason = "RGB path (alpha channel is fully opaque)";
	}
	else
	{
		has_alpha = true;
		alpha_reason = "RGBA path (non-opaque pixels present)";
	}

	printf("Input : %s  (%dx%d, source channels=%d)\n",
		input_path.c_str(), base.width, base.height, channels);
	printf("Alpha : %s\n", alpha_reason);
	printf("Output: %s  (%s, quality=%d%s)\n",
		output_path.c_str(),
		srgb ? "BC7_UNORM_SRGB" : "BC7_UNORM",
		quality, gen_mips ? ", mipmapped" : "");

	// The transcoder lookup tables must be initialized before using any
	// block encoder, including bc7f.
	basist::basisu_transcoder_init();

	// Build the mip chain (or just the base level).
	std::vector<Image> mips;
	mips.push_back(base);
	if (gen_mips)
	{
		while (mips.back().width > 1 || mips.back().height > 1)
			mips.push_back(DownsampleBox(mips.back()));
	}

	// Encode every mip level to BC7.
	std::vector<std::vector<uint8_t>> mip_blocks;
	mip_blocks.reserve(mips.size());
	for (size_t i = 0; i < mips.size(); ++i)
	{
		mip_blocks.push_back(EncodeBC7(mips[i], bc7f_flags, has_alpha));
		printf("  mip %2zu: %4dx%-4d -> %8zu bytes\n",
			i, mips[i].width, mips[i].height, mip_blocks.back().size());
	}

	if (!WriteDDS(output_path.c_str(), base.width, base.height, srgb, mip_blocks))
		return 1;

	printf("Done.\n");
	return 0;
}
