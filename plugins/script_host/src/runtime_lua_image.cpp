// runtime_lua_image.cpp —— process(img) 的 Lua userdata 绑定（图像原语）。
//
// 设计要点：
//   · userdata 只借用宿主/S3 构造的 ScriptImage，不拥有、不释放；process 调用返回后
//     管理器调用 invalidateImageUserdata 把全部已发出的 img 置失效，脚本把 img 存到
//     全局下次再用会拿到明确的 "img 已失效"，而不是踩悬空指针；
//   · 元表方法直接调 ScriptImage 的 C++ 成员（契约见 include/script_image.h），
//     参数校验/坐标换算都在 S3 里做，这一层只做 Lua ↔ C++ 类型搬运；
//   · 每个方法都返回 bool[, err]（读像素返回整数或 nil,err），脚本可以按返回值
//     决定继续还是中止。

#include "lua_image_api.h"

#include <cstdint>
#include <string>

extern "C" {
#include "lua.h"
#include "lauxlib.h"
}

#include "script_image.h"

namespace script_host {

namespace {

/** @brief userdata 本体：只存指针 + 是否仍有效（失效检查见 checkImage）。 */
struct ImageBox {
    ScriptImage* image = nullptr; /**< 只在 process(img) 调用期间非空 */
};

/** @brief img 元表名（进程内唯一，registry 里按名字找）。 */
constexpr char kImageMetatable[] = "script_host.image";

/** @brief registry 里登记"本次调用创建过的 userdata"的键。 */
constexpr char kImageInstancesKey[] = "script_host.image_instances";

/**
 * @brief 取 userdata 里的 ImageBox 并校验图像仍有效。
 * @param[in] lua lua_State。
 * @param[in] index 栈下标（1 起）。
 * @return 有效时返回盒子；无效/类型不对时压入 nil+err 并返回 nullptr。
 */
ImageBox* checkImage(lua_State* lua, int index) {
    auto* box = static_cast<ImageBox*>(lua_touserdata(lua, index));
    if (box == nullptr || box->image == nullptr) {
        lua_pushnil(lua);
        lua_pushliteral(lua, "img 已失效：只能在 process(img) 调用期间使用");
        return nullptr;
    }
    return box;
}

/** @brief 把 ScriptImage 的 bool+error 结果压成 Lua 的 true / false,err。 */
void pushResult(lua_State* lua, bool ok, const std::string& error) {
    lua_pushboolean(lua, ok ? 1 : 0);
    if (!ok) {
        lua_pushlstring(lua, error.data(), error.size());
    }
}

/** @brief img:width() -> 整数。 */
int imageWidth(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    lua_pushinteger(lua, box->image->width());
    return 1;
}

/** @brief img:height() -> 整数。 */
int imageHeight(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    lua_pushinteger(lua, box->image->height());
    return 1;
}

/** @brief img:stride() -> 整数（字节，可为负）。 */
int imageStride(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    lua_pushinteger(lua, box->image->stride());
    return 1;
}

/** @brief img:channels() -> 整数。 */
int imageChannels(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    lua_pushinteger(lua, box->image->channels());
    return 1;
}

/** @brief img:getPixel(x, y) -> 整数 ARGB / nil,err。 */
int imageGetPixel(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    const int x = static_cast<int>(luaL_checkinteger(lua, 2));
    const int y = static_cast<int>(luaL_checkinteger(lua, 3));
    std::uint32_t argb = 0;
    std::string error;
    if (!box->image->getPixel(x, y, argb, error)) {
        lua_pushnil(lua);
        lua_pushlstring(lua, error.data(), error.size());
        return 2;
    }
    lua_pushinteger(lua, static_cast<lua_Integer>(argb));
    return 1;
}

/** @brief img:setPixel(x, y, argb) -> true / false,err。 */
int imageSetPixel(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    const int x = static_cast<int>(luaL_checkinteger(lua, 2));
    const int y = static_cast<int>(luaL_checkinteger(lua, 3));
    const auto argb = static_cast<std::uint32_t>(luaL_checkinteger(lua, 4));
    std::string error;
    const bool ok = box->image->setPixel(x, y, argb, error);
    pushResult(lua, ok, error);
    return ok ? 1 : 2;
}

/** @brief img:fill(argb) -> true / false,err。 */
int imageFill(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    const auto argb = static_cast<std::uint32_t>(luaL_checkinteger(lua, 2));
    std::string error;
    const bool ok = box->image->fill(argb, error);
    pushResult(lua, ok, error);
    return ok ? 1 : 2;
}

/** @brief img:drawRect(x, y, w, h, argb[, filled]) -> true / false,err。 */
int imageDrawRect(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    const int x = static_cast<int>(luaL_checkinteger(lua, 2));
    const int y = static_cast<int>(luaL_checkinteger(lua, 3));
    const int w = static_cast<int>(luaL_checkinteger(lua, 4));
    const int h = static_cast<int>(luaL_checkinteger(lua, 5));
    const auto argb = static_cast<std::uint32_t>(luaL_checkinteger(lua, 6));
    const bool filled = lua_toboolean(lua, 7) != 0;
    std::string error;
    const bool ok = box->image->drawRect(x, y, w, h, argb, filled, error);
    pushResult(lua, ok, error);
    return ok ? 1 : 2;
}

/** @brief img:drawText(x, y, text, argb, fontSize) -> true / false,err。 */
int imageDrawText(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    const int x = static_cast<int>(luaL_checkinteger(lua, 2));
    const int y = static_cast<int>(luaL_checkinteger(lua, 3));
    std::size_t textLength = 0;
    const char* text = luaL_checklstring(lua, 4, &textLength);
    const auto argb = static_cast<std::uint32_t>(luaL_checkinteger(lua, 5));
    const int fontSize = static_cast<int>(luaL_checkinteger(lua, 6));
    std::string error;
    const bool ok = box->image->drawText(x, y, std::string(text, textLength), argb, fontSize, error);
    pushResult(lua, ok, error);
    return ok ? 1 : 2;
}

/** @brief img:drawImage(path, x, y[, w, h]) -> true / false,err。 */
int imageDrawImage(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    std::size_t pathLength = 0;
    const char* path = luaL_checklstring(lua, 2, &pathLength);
    const int x = static_cast<int>(luaL_checkinteger(lua, 3));
    const int y = static_cast<int>(luaL_checkinteger(lua, 4));
    // w/h 省略或 <= 0 表示用原图尺寸。
    const int w = static_cast<int>(luaL_optinteger(lua, 5, 0));
    const int h = static_cast<int>(luaL_optinteger(lua, 6, 0));
    std::string error;
    const bool ok =
        box->image->drawImage(std::string(path, pathLength), x, y, w, h, error);
    pushResult(lua, ok, error);
    return ok ? 1 : 2;
}

/** @brief img:mosaic(x, y, w, h, block) -> true / false,err。 */
int imageMosaic(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    const int x = static_cast<int>(luaL_checkinteger(lua, 2));
    const int y = static_cast<int>(luaL_checkinteger(lua, 3));
    const int w = static_cast<int>(luaL_checkinteger(lua, 4));
    const int h = static_cast<int>(luaL_checkinteger(lua, 5));
    const int block = static_cast<int>(luaL_checkinteger(lua, 6));
    std::string error;
    const bool ok = box->image->mosaic(x, y, w, h, block, error);
    pushResult(lua, ok, error);
    return ok ? 1 : 2;
}

/** @brief img:blur(x, y, w, h, radius) -> true / false,err。 */
int imageBlur(lua_State* lua) {
    ImageBox* box = checkImage(lua, 1);
    if (box == nullptr) {
        return 2;
    }
    const int x = static_cast<int>(luaL_checkinteger(lua, 2));
    const int y = static_cast<int>(luaL_checkinteger(lua, 3));
    const int w = static_cast<int>(luaL_checkinteger(lua, 4));
    const int h = static_cast<int>(luaL_checkinteger(lua, 5));
    const int radius = static_cast<int>(luaL_checkinteger(lua, 6));
    std::string error;
    const bool ok = box->image->blur(x, y, w, h, radius, error);
    pushResult(lua, ok, error);
    return ok ? 1 : 2;
}

/** @brief __gc：只清指针（图像归 S3 所有，不能 delete）。 */
int imageGc(lua_State* lua) {
    auto* box = static_cast<ImageBox*>(lua_touserdata(lua, 1));
    if (box != nullptr) {
        box->image = nullptr;
    }
    return 0;
}

/** @brief 取出（必要时创建）registry 里的"本次调用创建过的 img"列表。 */
void pushInstanceList(lua_State* lua) {
    lua_getfield(lua, LUA_REGISTRYINDEX, kImageInstancesKey);
    if (lua_istable(lua, -1)) {
        return;
    }
    lua_pop(lua, 1);
    lua_newtable(lua);
    lua_pushvalue(lua, -1);
    lua_setfield(lua, LUA_REGISTRYINDEX, kImageInstancesKey);
}

}  // namespace

void installImageApi(lua_State* lua) {
    if (luaL_newmetatable(lua, kImageMetatable) == 0) {
        lua_pop(lua, 1);  // 已经注册过
        return;
    }
    const luaL_Reg methods[] = {
        {"width", &imageWidth},       {"height", &imageHeight},
        {"stride", &imageStride},     {"channels", &imageChannels},
        {"getPixel", &imageGetPixel}, {"setPixel", &imageSetPixel},
        {"fill", &imageFill},         {"drawRect", &imageDrawRect},
        {"drawText", &imageDrawText}, {"drawImage", &imageDrawImage},
        {"mosaic", &imageMosaic},     {"blur", &imageBlur},
        {nullptr, nullptr},
    };
    luaL_setfuncs(lua, methods, 0);
    // __index 指向元表自己：方法直接按名字查，不需要每实例复制。
    lua_pushvalue(lua, -1);
    lua_setfield(lua, -2, "__index");
    lua_pushcfunction(lua, &imageGc);
    lua_setfield(lua, -2, "__gc");
    lua_pop(lua, 1);
}

void pushImageUserdata(lua_State* lua, ScriptImage* image) {
    auto* box = static_cast<ImageBox*>(lua_newuserdatauv(lua, sizeof(ImageBox), 0));
    box->image = image;
    luaL_setmetatable(lua, kImageMetatable);

    // 登记到本次调用的实例表：process 返回后统一失效，防止脚本把 img 存到全局。
    pushInstanceList(lua);
    lua_pushvalue(lua, -2);  // 复制一份 userdata 作为表值
    lua_rawseti(lua, -2, static_cast<lua_Integer>(lua_rawlen(lua, -2) + 1));
    lua_pop(lua, 1);
}

void invalidateImageUserdata(lua_State* lua) {
    lua_getfield(lua, LUA_REGISTRYINDEX, kImageInstancesKey);
    if (lua_istable(lua, -1)) {
        const lua_Integer count = static_cast<lua_Integer>(lua_rawlen(lua, -1));
        for (lua_Integer index = 1; index <= count; ++index) {
            lua_rawgeti(lua, -1, index);
            auto* box = static_cast<ImageBox*>(lua_touserdata(lua, -1));
            if (box != nullptr) {
                box->image = nullptr;
            }
            lua_pop(lua, 1);
        }
        // 清空列表，避免下次调用继续累积。
        lua_newtable(lua);
        lua_setfield(lua, LUA_REGISTRYINDEX, kImageInstancesKey);
    }
    lua_pop(lua, 1);
}

}  // namespace script_host
