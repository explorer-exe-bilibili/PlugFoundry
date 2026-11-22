// ============================================================================
//  script_host/include/lua_image_api.h —— 内部头：process(img) 的 Lua userdata 绑定
//
//  只被 runtime_lua.cpp / runtime_lua_image.cpp 包含，不属于对外接口。
//  图像对象的生命周期严格限制在一次 process(img) 调用内：
//    · pushImageUserdata 把 ScriptImage* 包成 userdata 并登记到 registry；
//    · 调用返回后 invalidateImageUserdata 把登记的 userdata 全部置失效，
//      脚本把 img 存到全局后续再用会得到明确的 "img 已失效" 错误，而不是踩悬空指针。
// ============================================================================

#pragma once

struct lua_State;

namespace script_host {

class ScriptImage;

/**
 * @brief 注册 img 元表与方法（每个 lua_State 只需调用一次）。
 * @param[in] lua lua_State。
 */
void installImageApi(lua_State* lua);

/**
 * @brief 创建一个指向 image 的 userdata 并压栈。
 * @param[in] lua   lua_State。
 * @param[in] image 图像视图；只借用，不拥有。
 */
void pushImageUserdata(lua_State* lua, ScriptImage* image);

/**
 * @brief 使本脚本线程创建的全部 img userdata 失效（process 调用返回后调用）。
 * @param[in] lua lua_State。
 */
void invalidateImageUserdata(lua_State* lua);

}  // namespace script_host
