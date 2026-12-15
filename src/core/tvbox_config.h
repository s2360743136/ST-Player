#pragma once

// TVBox（和它的分支 FongMi、影视仓……）的"配置地址"返回的内容，只做纯计算（下载、取字段在界面层）。
// 本来是一份 JSON（sites 是站点、lives 是直播列表……），但常常包了一层：
//   - 伪装成图片：一张 JPEG 后面接着"8 个字母数字 + **"，再后面是 base64 的 JSON（饭太硬就是这样）
//   - 整段 base64
//   - 加密：十六进制文字、以 "2423" 开头（AES-CBC，密钥写在内容里）——暂不支持，报出来
// 拆掉这层以后，TVBox 允许、标准 JSON 不允许的写法（// 和 /* */ 注释、] } 前面多余的逗号）也清掉，交给 Qt 的 JSON 解析。

#include <expected>
#include <string>
#include <string_view>

namespace mp {

// 拆包装、清写法：成功返回标准 JSON 文本，认不出返回给人看的原因
[[nodiscard]] std::expected<std::string, std::string> unwrap_tvbox_config(std::string_view raw);

// 去掉字符串外面的 // 和 /* */ 注释、] 和 } 前面多余的逗号；字符串里的东西（如 "http://…"）原样不动
[[nodiscard]] std::string clean_json_text(std::string_view text);

}  // namespace mp
