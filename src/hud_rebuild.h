// Cyberpunk 2077's two compute shaders that lay the HUD on the frame, each made again with one more output: how
// much the HUD covers each pixel, written into the alpha of the frame with the HUD (the game writes 1 there). What
// that is for is told in framewarp.cpp ("The HUD's cover, from the game's own step").
//
// Nothing of the game's is in this file. Its shaders are known by their size and digest, and are made again as the
// game runs, from the game's own copy: taken apart into text, changed in a few lines, put together and signed, all
// by Microsoft's shader compiler (dxcompiler.dll and dxil.dll, of the DirectX Shader Compiler or the Windows SDK).
// Without those two files nothing is made, and the add-on works the HUD's cover out for itself as it did before.
#pragma once
#include <windows.h>
#include <dxcapi.h>
#include <wrl/client.h>
#include <cstring>
#include <string>
#include <vector>

namespace HudRebuild
{
	// What the game's two shaders are known by: the container's size, and the digest at its 4th byte. The first
	// runs the tiles of the screen with HUD in them ('A'), the second the others ('B').
	struct Known
	{
		unsigned int size;
		unsigned char digest[16];
		char kind;
	};
	static const Known KNOWN[2] = {
		{21756, {67, 195, 84, 6, 220, 211, 135, 60, 136, 64, 37, 186, 47, 166, 162, 43}, 'A'},
		{9320, {5, 147, 15, 83, 122, 7, 116, 74, 116, 187, 62, 187, 73, 16, 115, 22}, 'B'},
	};
	inline int known(const void *code, size_t size)
	{
		for (int k = 0; k < 2; k++)
			if (code != nullptr && size == KNOWN[k].size && memcmp(static_cast<const unsigned char *>(code) + 4, KNOWN[k].digest, 16) == 0)
				return k;
		return -1;
	}

	// Microsoft's compiler, loaded.
	struct Tools
	{
		DxcCreateInstanceProc compiler = nullptr, signer = nullptr;
		std::wstring from;
	};

	inline bool there(const std::wstring &path)
	{
		const DWORD is = GetFileAttributesW(path.c_str());
		return is != INVALID_FILE_ATTRIBUTES && (is & FILE_ATTRIBUTE_DIRECTORY) == 0;
	}
	// dxcompiler.dll, and dxil.dll if it is there, from `folder` (which ends in a backslash).
	inline bool load_from(const std::wstring &folder, Tools &tools)
	{
		if (!there(folder + L"dxcompiler.dll"))
			return false;
		const HMODULE compiler = LoadLibraryExW((folder + L"dxcompiler.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
		if (compiler == nullptr)
			return false;
		tools.compiler = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(compiler, "DxcCreateInstance"));
		if (tools.compiler == nullptr)
			return false;
		// (The signing is dxil.dll's; a compiler of 2025 or later can do it itself.)
		tools.signer = tools.compiler;
		if (there(folder + L"dxil.dll"))
			if (const HMODULE dxil = LoadLibraryExW((folder + L"dxil.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH))
				if (const auto create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(dxil, "DxcCreateInstance")))
					tools.signer = create;
		tools.from = folder;
		return true;
	}
	// The newest Windows SDK's folder of tools that has the compiler in it ("" if none).
	inline std::wstring sdk_folder()
	{
		wchar_t root[MAX_PATH] = L"";
		for (const DWORD view : {RRF_SUBKEY_WOW6432KEY, RRF_SUBKEY_WOW6464KEY})
		{
			DWORD size = sizeof(root);
			if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows Kits\\Installed Roots", L"KitsRoot10", RRF_RT_REG_SZ | view, nullptr, root, &size) == ERROR_SUCCESS &&
				root[0] != 0)
				break;
			root[0] = 0;
		}
		if (root[0] == 0)
			return L"";
		std::wstring bin = root;
		if (bin.back() != L'\\')
			bin += L'\\';
		bin += L"bin\\";
		std::wstring best;
		unsigned long long best_version = 0;
		WIN32_FIND_DATAW found;
		const HANDLE find = FindFirstFileW((bin + L"10.*").c_str(), &found);
		if (find == INVALID_HANDLE_VALUE)
			return L"";
		do
		{
			unsigned int a = 0, b = 0, c = 0, d = 0;
			if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || swscanf_s(found.cFileName, L"%u.%u.%u.%u", &a, &b, &c, &d) != 4)
				continue;
			const unsigned long long version = (static_cast<unsigned long long>(a) << 48) | (static_cast<unsigned long long>(b) << 32) | (static_cast<unsigned long long>(c) << 16) | d;
			const std::wstring folder = bin + found.cFileName + L"\\x64\\";
			if (version > best_version && there(folder + L"dxcompiler.dll"))
			{
				best_version = version;
				best = folder;
			}
		} while (FindNextFileW(find, &found));
		FindClose(find);
		return best;
	}
	// From `folder` (next to the add-on), or else from the Windows SDK if one is installed.
	inline bool load(const std::wstring &folder, Tools &tools)
	{
		if (load_from(folder, tools))
			return true;
		const std::wstring sdk = sdk_folder();
		return !sdk.empty() && load_from(sdk, tools);
	}

	// `a` is in `text` exactly once, and is put as `b`.
	inline bool once(std::string &text, const std::string &a, const std::string &b)
	{
		const size_t at = text.find(a);
		if (at == std::string::npos || text.find(a, at + 1) != std::string::npos)
			return false;
		text.replace(at, a.size(), b);
		return true;
	}
	// The change, on the shader's text as the compiler writes it out.
	inline bool change(std::string &t, char kind)
	{
		const std::string one = "float 1.000000e+00, i8 15)";
		if (kind == 'A')
		{
			// (1 - HUD alpha) x (1 - HUD shadow): what the game multiplies the frame under the HUD by.
			if (!once(t, "  %1623 = call float @dx.op.dot3.f32(", "  %fw.t = fmul fast float %1525, %1583\n  %1623 = call float @dx.op.dot3.f32("))
				return false;
			if (!once(t, "  %1663 = extractvalue %dx.types.CBufRet.f32 %1087, 1\n",
					"  %fw.t1 = phi float [ %fw.t, %1619 ], [ 1.000000e+00, %1299 ]\n  %1663 = extractvalue %dx.types.CBufRet.f32 %1087, 1\n"))
				return false;
			// (The glitch effect mixes its noise over the result by %1866.)
			if (!once(t, "  %1878 = fadd fast float %1875, %1681\n",
					"  %1878 = fadd fast float %1875, %1681\n  %fw.g = fsub fast float 1.000000e+00, %1866\n  %fw.t2 = fmul fast float %fw.t1, %fw.g\n"))
				return false;
			const std::string joins = "  %1882 = phi float ";
			const size_t at = t.find(joins);
			if (at == std::string::npos || t.find(joins, at + 1) != std::string::npos)
				return false;
			const size_t end = t.find('\n', at);
			if (end == std::string::npos)
				return false;
			t.insert(end + 1, "  %fw.t3 = phi float [ 1.000000e+00, %0 ], [ %fw.t2, %1773 ], [ %fw.t1, %1678 ]\n");
			// The cover, 1 - that, kept between 0 and 1, in place of the 1 the game writes.
			const std::string store = "  call void @dx.op.textureStore.f32(i32 67, %dx.types.Handle %2, i32 %28, i32 %29, i32 undef, float %2398, float %2399, float %2400, ";
			return once(t, store + one, "  %fw.c0 = fsub fast float 1.000000e+00, %fw.t3\n  %fw.c = call float @dx.op.unary.f32(i32 7, float %fw.c0)\n" + store + "float %fw.c, i8 15)");
		}
		// (No HUD in these parts of the screen: no cover.)
		const std::string store = "  call void @dx.op.textureStore.f32(i32 67, %dx.types.Handle %2, i32 %25, i32 %26, i32 undef, float %562, float %563, float %564, ";
		return once(t, store + one, store + "float 0.000000e+00, i8 15)");
	}

	inline std::string told(IDxcOperationResult *result)
	{
		Microsoft::WRL::ComPtr<IDxcBlobEncoding> errors;
		if (result == nullptr || FAILED(result->GetErrorBuffer(&errors)) || errors == nullptr || errors->GetBufferSize() == 0)
			return "";
		std::string text(static_cast<const char *>(errors->GetBufferPointer()), errors->GetBufferSize());
		while (!text.empty() && (text.back() == 0 || text.back() == '\n' || text.back() == '\r'))
			text.pop_back();
		return text.substr(0, 300);
	}

	// The game's shader `code` (one of the two, of `kind`) made again with its one more output. Empty, with `why`
	// saying what went wrong, if it could not be.
	inline std::vector<unsigned char> rebuild(const Tools &tools, char kind, const void *code, size_t size, std::string &why)
	{
		using Microsoft::WRL::ComPtr;
		std::vector<unsigned char> made;
		ComPtr<IDxcLibrary> library;
		ComPtr<IDxcCompiler> compiler;
		ComPtr<IDxcAssembler> assembler;
		ComPtr<IDxcValidator> validator;
		if (tools.compiler == nullptr || FAILED(tools.compiler(CLSID_DxcLibrary, IID_PPV_ARGS(&library))) || FAILED(tools.compiler(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler))) ||
			FAILED(tools.compiler(CLSID_DxcAssembler, IID_PPV_ARGS(&assembler))) || FAILED(tools.signer(CLSID_DxcValidator, IID_PPV_ARGS(&validator))))
		{
			why = "the compiler's parts could not be had";
			return made;
		}
		// Taken apart.
		ComPtr<IDxcBlobEncoding> source, text_blob;
		if (FAILED(library->CreateBlobWithEncodingFromPinned(code, static_cast<UINT32>(size), 0, &source)) || FAILED(compiler->Disassemble(source.Get(), &text_blob)) ||
			text_blob == nullptr)
		{
			why = "it could not be taken apart";
			return made;
		}
		std::string text;
		text.reserve(text_blob->GetBufferSize());
		for (const char *p = static_cast<const char *>(text_blob->GetBufferPointer()), *end = p + text_blob->GetBufferSize(); p != end; ++p)
			if (*p != '\r' && *p != 0)
				text += *p;
		// Changed.
		if (!change(text, kind))
		{
			why = "its text is not as it was when the change was written";
			return made;
		}
		// Put together.
		ComPtr<IDxcBlobEncoding> changed;
		ComPtr<IDxcOperationResult> result;
		HRESULT status = E_FAIL;
		if (FAILED(library->CreateBlobWithEncodingFromPinned(text.data(), static_cast<UINT32>(text.size()), CP_UTF8, &changed)) ||
			FAILED(assembler->AssembleToContainer(changed.Get(), &result)) || result == nullptr || FAILED(result->GetStatus(&status)) || FAILED(status))
		{
			why = "it could not be put together: " + told(result.Get());
			return made;
		}
		ComPtr<IDxcBlob> container;
		if (FAILED(result->GetResult(&container)) || container == nullptr || container->GetBufferSize() < 32)
		{
			why = "nothing came of putting it together";
			return made;
		}
		// Checked and signed (the card's driver takes no shader that is not).
		ComPtr<IDxcOperationResult> checked;
		status = E_FAIL;
		if (FAILED(validator->Validate(container.Get(), DxcValidatorFlags_InPlaceEdit, &checked)) || checked == nullptr || FAILED(checked->GetStatus(&status)) || FAILED(status))
		{
			why = "it did not pass the compiler's check: " + told(checked.Get());
			return made;
		}
		const unsigned char *const bytes = static_cast<const unsigned char *>(container->GetBufferPointer());
		bool is_signed = false;
		for (int i = 4; i < 20; i++)
			is_signed = is_signed || bytes[i] != 0;
		if (memcmp(bytes, "DXBC", 4) != 0 || !is_signed)
		{
			why = "it came out unsigned (dxil.dll is needed next to dxcompiler.dll)";
			return made;
		}
		made.assign(bytes, bytes + container->GetBufferSize());
		return made;
	}
}
