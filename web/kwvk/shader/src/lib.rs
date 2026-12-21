use naga::{
    back::wgsl,
    front::spv,
    valid::{Capabilities, ValidationFlags, Validator},
    AddressSpace, Binding, ImageClass, ImageDimension, ResourceBinding, ScalarKind, ShaderStage,
    StorageAccess, TypeInner,
};
use serde::{Deserialize, Serialize};
use std::{mem, slice};

#[derive(Deserialize, Default)]
#[serde(rename_all = "camelCase")]
struct ShaderOptions {
    stage: String,
    entry_point: String,
    flip_y: bool,
    push_group: Option<u32>,
    arrays: Option<serde_json::Value>,
    features: Option<Vec<String>>,
    limits: Option<serde_json::Value>,
    storage_formats: Option<serde_json::Value>,
    spec: Option<serde_json::Value>,
    link: Option<serde_json::Value>,
    subgroup_size: Option<u32>,
    keep_read_only: Option<bool>,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
struct ShaderResult {
    wgsl: String,
    entry_point: String,
    bindings: Vec<ShaderBinding>,
    push_constant_size: Option<u32>,
    varyings: Vec<serde_json::Value>,
    requires: Vec<String>,
    dispatch_scale: Option<[u32; 3]>,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
struct ShaderBinding {
    set: u32,
    binding: u32,
    group: u32,
    wgsl_binding: u32,
    kind: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    view_dimension: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    sample_type: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    multisampled: Option<bool>,
    #[serde(skip_serializing_if = "Option::is_none")]
    format: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    access: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    array_index: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    texel: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    ro: Option<bool>,
}

#[derive(Serialize)]
struct ErrorResult {
    error: String,
}

fn stage_from_name(name: &str) -> Result<ShaderStage, String> {
    match name {
        "vertex" => Ok(ShaderStage::Vertex),
        "fragment" => Ok(ShaderStage::Fragment),
        "compute" => Ok(ShaderStage::Compute),
        _ => Err(format!("unsupported shader stage: {name}")),
    }
}

fn dimension_name(dim: ImageDimension, arrayed: bool) -> String {
    match (dim, arrayed) {
        (ImageDimension::D1, false) => "1d",
        (ImageDimension::D1, true) => "1d-array",
        (ImageDimension::D2, false) => "2d",
        (ImageDimension::D2, true) => "2d-array",
        (ImageDimension::D3, _) => "3d",
        (ImageDimension::Cube, false) => "cube",
        (ImageDimension::Cube, true) => "cube-array",
    }.to_string()
}

fn scalar_sample_type(kind: ScalarKind) -> &'static str {
    match kind {
        ScalarKind::Sint => "sint",
        ScalarKind::Uint => "uint",
        _ => "float",
    }
}

fn storage_format_name(format: naga::StorageFormat) -> String {
    use naga::StorageFormat::*;
    let name = match format {
        R8Unorm => "r8unorm", R8Snorm => "r8snorm", R8Uint => "r8uint", R8Sint => "r8sint",
        R16Uint => "r16uint", R16Sint => "r16sint", R16Float => "r16float",
        Rg8Unorm => "rg8unorm", Rg8Snorm => "rg8snorm", Rg8Uint => "rg8uint", Rg8Sint => "rg8sint",
        R32Uint => "r32uint", R32Sint => "r32sint", R32Float => "r32float",
        Rg16Uint => "rg16uint", Rg16Sint => "rg16sint", Rg16Float => "rg16float",
        Rgba8Unorm => "rgba8unorm", Rgba8Snorm => "rgba8snorm", Rgba8Uint => "rgba8uint", Rgba8Sint => "rgba8sint",
        Bgra8Unorm => "bgra8unorm",
        Rgb10a2Uint => "rgb10a2uint", Rgb10a2Unorm => "rgb10a2unorm",
        Rg32Uint => "rg32uint", Rg32Sint => "rg32sint", Rg32Float => "rg32float",
        Rgba16Uint => "rgba16uint", Rgba16Sint => "rgba16sint", Rgba16Float => "rgba16float",
        Rgba32Uint => "rgba32uint", Rgba32Sint => "rgba32sint", Rgba32Float => "rgba32float",
        R11G11B10Float => "rg11b10ufloat",
    };
    name.to_string()
}

fn binding_kind(space: &AddressSpace, inner: &TypeInner) -> Result<(String, Option<String>, Option<String>, Option<bool>, Option<String>, Option<String>, Option<bool>), String> {
    match space {
        AddressSpace::Uniform => Ok(("uniform".into(), None, None, None, None, None, None)),
        AddressSpace::Storage { access } => {
            let writable = access.contains(StorageAccess::STORE);
            Ok((if writable { "storage" } else { "read-only-storage" }.into(),
                None, None, None, None, None, Some(!writable)))
        }
        AddressSpace::Handle => match inner {
            TypeInner::Sampler { comparison } => Ok((if *comparison { "comparison-sampler" } else { "sampler" }.into(),
                None, None, None, None, None, None)),
            TypeInner::Image { dim, arrayed, class } => match class {
                ImageClass::Sampled { kind, multi } => Ok(("texture".into(), Some(dimension_name(*dim, *arrayed)),
                    Some(scalar_sample_type(*kind).into()), Some(*multi), None, None, None)),
                ImageClass::Depth { multi } => Ok(("texture".into(), Some(dimension_name(*dim, *arrayed)),
                    Some("depth".into()), Some(*multi), None, None, None)),
                ImageClass::Storage { format, access } => {
                    let can_read = access.contains(StorageAccess::LOAD);
                    let can_write = access.contains(StorageAccess::STORE);
                    let access_name = match (can_read, can_write) {
                        (true, true) => "read-write",
                        (true, false) => "read-only",
                        (false, true) => "write-only",
                        (false, false) => "write-only",
                    };
                    Ok(("storage-texture".into(), Some(dimension_name(*dim, *arrayed)), None, None,
                        Some(storage_format_name(*format)), Some(access_name.into()), None))
                }
            },
            TypeInner::BindingArray { .. } => Err("descriptor binding arrays require array-flattening support".into()),
            _ => Err(format!("unsupported handle resource type: {inner:?}")),
        },
        _ => Err(format!("unsupported resource address space: {space:?}")),
    }
}

fn translate_impl(spirv_bytes: &[u8], options_json: &str) -> Result<ShaderResult, String> {
    if spirv_bytes.len() < 20 || spirv_bytes.len() % 4 != 0 {
        return Err("SPIR-V input must contain a complete header and 32-bit words".into());
    }
    let options: ShaderOptions = serde_json::from_str(options_json).map_err(|e| format!("invalid shader options: {e}"))?;
    let requested_stage = stage_from_name(&options.stage)?;
    let words = spirv_bytes.chunks_exact(4).map(|chunk| {
        u32::from_le_bytes([chunk[0], chunk[1], chunk[2], chunk[3]])
    });
    let mut spv_options = spv::Options::default();
    spv_options.adjust_coordinate_space = options.flip_y;
    spv_options.strict_capabilities = false;
    let mut module = spv::Frontend::new(words, &spv_options)
        .parse()
        .map_err(|e| format!("SPIR-V parse failed: {e}"))?;

    let mut push_constant_size = None;
    let mut max_group = 0u32;
    for (_, global) in module.global_variables.iter() {
        if let Some(binding) = &global.binding {
            max_group = max_group.max(binding.group.saturating_add(1));
        }
    }
    let push_group = options.push_group.unwrap_or(max_group);
    for (_, global) in module.global_variables.iter_mut() {
        if global.space == AddressSpace::Immediate {
            let ty = &module.types[global.ty].inner;
            let span = match ty {
                TypeInner::Struct { span, .. } => *span,
                _ => return Err("push constant block is not a struct".into()),
            };
            push_constant_size = Some(span);
            global.space = AddressSpace::Uniform;
            global.binding = Some(ResourceBinding { group: push_group, binding: 0 });
        }
    }

    let mut bindings = Vec::new();
    for (_, global) in module.global_variables.iter() {
        let Some(resource) = &global.binding else { continue };
        let inner = &module.types[global.ty].inner;
        if let TypeInner::BindingArray { .. } = inner {
            return Err(format!("descriptor array at set {} binding {} is not yet flattened", resource.group, resource.binding));
        }
        let (kind, view_dimension, sample_type, multisampled, format, access, ro) =
            binding_kind(&global.space, inner)?;
        bindings.push(ShaderBinding {
            set: resource.group,
            binding: resource.binding,
            group: resource.group,
            wgsl_binding: resource.binding,
            kind,
            view_dimension,
            sample_type,
            multisampled,
            format,
            access,
            array_index: None,
            texel: None,
            ro,
        });
    }

    let entry_name = if options.entry_point.is_empty() { "main" } else { &options.entry_point };
    let entry = module.entry_points.iter().find(|entry| entry.name == entry_name && entry.stage == requested_stage)
        .ok_or_else(|| format!("entry point {entry_name} for {} stage was not found", options.stage))?;
    let dispatch_scale = if requested_stage == ShaderStage::Compute {
        Some(entry.workgroup_size)
    } else {
        None
    };

    let info = Validator::new(ValidationFlags::all(), Capabilities::all())
        .validate(&module)
        .map_err(|e| format!("SPIR-V validation failed: {e}"))?;
    let wgsl = wgsl::write_string(&module, &info, wgsl::WriterFlags::empty())
        .map_err(|e| format!("WGSL generation failed: {e}"))?;

    let mut requires = Vec::new();
    if options.features.as_ref().is_some_and(|f| f.iter().any(|v| v == "shader-f16")) {
        requires.push("shader-f16".to_string());
    }
    Ok(ShaderResult {
        wgsl,
        entry_point: entry_name.to_string(),
        bindings,
        push_constant_size,
        varyings: Vec::new(),
        requires,
        dispatch_scale,
    })
}

fn pack_result(bytes: Vec<u8>) -> u64 {
    let boxed = bytes.into_boxed_slice();
    let len = boxed.len() as u32;
    let ptr = Box::into_raw(boxed) as *mut u8 as u32;
    ((ptr as u64) << 32) | len as u64
}

fn error_result(error: String) -> u64 {
    pack_result(serde_json::to_vec(&ErrorResult { error }).unwrap_or_else(|_| b"{\"error\":\"serialization failed\"}".to_vec()))
}

#[no_mangle]
pub extern "C" fn alloc_input(length: u32) -> u32 {
    let boxed = vec![0u8; length as usize].into_boxed_slice();
    Box::into_raw(boxed) as *mut u8 as u32
}

#[no_mangle]
pub extern "C" fn free_input(pointer: u32, length: u32) {
    if pointer == 0 { return; }
    let slice = std::ptr::slice_from_raw_parts_mut(pointer as *mut u8, length as usize);
    unsafe { drop(Box::from_raw(slice)); }
}

#[no_mangle]
pub extern "C" fn free_result(pointer: u32, length: u32) {
    if pointer == 0 { return; }
    let slice = std::ptr::slice_from_raw_parts_mut(pointer as *mut u8, length as usize);
    unsafe { drop(Box::from_raw(slice)); }
}

#[no_mangle]
pub extern "C" fn translate(spv_pointer: u32, spv_length: u32, opts_pointer: u32, opts_length: u32) -> u64 {
    let spv = unsafe { slice::from_raw_parts(spv_pointer as *const u8, spv_length as usize) };
    let opts = unsafe { slice::from_raw_parts(opts_pointer as *const u8, opts_length as usize) };
    let options = match std::str::from_utf8(opts) {
        Ok(value) => value,
        Err(e) => return error_result(format!("shader options are not UTF-8: {e}")),
    };
    match translate_impl(spv, options) {
        Ok(result) => pack_result(serde_json::to_vec(&result).unwrap_or_else(|e| {
            serde_json::to_vec(&ErrorResult { error: format!("shader result serialization failed: {e}") }).unwrap()
        })),
        Err(error) => error_result(error),
    }
}
