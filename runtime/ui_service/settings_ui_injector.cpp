#include "ui_service/settings_ui_injector.hpp"
#include "ui_service/web_settings_renderer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

#include "game/views.hpp"

namespace ark::runtime {

namespace {

constexpr Color3u8 kColWhite{250, 248, 255};
constexpr Color3u8 kColInkPrimary{48, 36, 66};
constexpr Color3u8 kColInkMuted{102, 90, 124};
constexpr Color3u8 kColDivider{148, 134, 174};
constexpr Color3u8 kColAccentOn{30, 134, 82};
constexpr Color3u8 kColAccentOff{136, 128, 158};
constexpr Color3u8 kColAccentSlider{52, 122, 198};
constexpr Color3u8 kColAccentAction{96, 58, 162};

constexpr float kRowW = 744.0f;
constexpr float kRowH = 72.0f;
constexpr float kRowStep = 80.0f;
constexpr float kRowHalfVis = 36.0f;

std::string format_float_short(float v) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(v));
    return std::string(buf);
}

std::string format_slider_value(float v, bool is_integer) {
    if (is_integer) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(std::llround(static_cast<double>(v))));
        return std::string(buf);
    }
    return format_float_short(v);
}

std::string basename_display(std::string_view path) {
    const size_t pos = path.find_last_of("/\\");
    if (pos == std::string_view::npos || pos + 1 >= path.size()) return std::string(path);
    return std::string(path.substr(pos + 1));
}

bool is_traditional_chinese_locale(std::string_view raw_locale) noexcept {
    if (raw_locale.size() < 5) return false;
    std::string lower;
    lower.reserve(std::min<size_t>(raw_locale.size(), 12u));
    for (size_t i = 0; i < raw_locale.size() && i < 12u; ++i) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(raw_locale[i]))));
    }
    return lower.starts_with("zh-hant") || lower.starts_with("zh_hant") ||
           lower.starts_with("zh-tw") || lower.starts_with("zh_tw") ||
           lower.starts_with("zh-hk") || lower.starts_with("zh_hk");
}

struct S2tCodepointPair {
    uint32_t sc;
    uint32_t tc;
};

constexpr std::array<S2tCodepointPair, 571> kS2tCodepoints = {{
    {0x4E0Eu, 0x8207u}, {0x4E13u, 0x5C08u}, {0x4E1Au, 0x696Du}, {0x4E1Cu, 0x6771u}, {0x4E24u, 0x5169u},
    {0x4E25u, 0x56B4u}, {0x4E2Au, 0x500Bu}, {0x4E34u, 0x81E8u}, {0x4E3Au, 0x70BAu}, {0x4E3Eu, 0x8209u},
    {0x4E48u, 0x9EBCu}, {0x4E49u, 0x7FA9u}, {0x4E60u, 0x7FD2u}, {0x4E66u, 0x66F8u}, {0x4E70u, 0x8CB7u},
    {0x4E71u, 0x4E82u}, {0x4E89u, 0x722Du}, {0x4E8Eu, 0x65BCu}, {0x4E91u, 0x96F2u}, {0x4EA7u, 0x7522u},
    {0x4EB2u, 0x89AAu}, {0x4EC5u, 0x50C5u}, {0x4ECEu, 0x5F9Eu}, {0x4EEAu, 0x5100u}, {0x4EECu, 0x5011u},
    {0x4EF7u, 0x50F9u}, {0x4F17u, 0x773Eu}, {0x4F18u, 0x512Au}, {0x4F1Au, 0x6703u}, {0x4F1Fu, 0x5049u},
    {0x4F20u, 0x50B3u}, {0x4F24u, 0x50B7u}, {0x4F53u, 0x9AD4u}, {0x4FA7u, 0x5074u}, {0x503Eu, 0x50BEu},
    {0x50A8u, 0x5132u}, {0x513Fu, 0x5152u}, {0x5173u, 0x95DCu}, {0x5174u, 0x8208u}, {0x517Bu, 0x990Au},
    {0x5185u, 0x5167u}, {0x518Cu, 0x518Au}, {0x5199u, 0x5BEBu}, {0x519Bu, 0x8ECDu}, {0x519Cu, 0x8FB2u},
    {0x51B2u, 0x885Du}, {0x51B3u, 0x6C7Au}, {0x51C0u, 0x6DE8u}, {0x51C6u, 0x6E96u}, {0x51CFu, 0x6E1Bu},
    {0x51E0u, 0x5E7Eu}, {0x51EDu, 0x6191u}, {0x51FBu, 0x64CAu}, {0x5212u, 0x5283u}, {0x5219u, 0x5247u},
    {0x521Au, 0x525Bu}, {0x521Bu, 0x5275u}, {0x5220u, 0x522Au}, {0x522Bu, 0x5225u}, {0x5242u, 0x5291u},
    {0x5251u, 0x528Du}, {0x5267u, 0x5287u}, {0x529Du, 0x52F8u}, {0x529Eu, 0x8FA6u}, {0x52A1u, 0x52D9u},
    {0x52A8u, 0x52D5u}, {0x52B1u, 0x52F5u}, {0x52B3u, 0x52DEu}, {0x52BFu, 0x52E2u}, {0x533Au, 0x5340u},
    {0x534Eu, 0x83EFu}, {0x534Fu, 0x5354u}, {0x5355u, 0x55AEu}, {0x5356u, 0x8CE3u}, {0x536Bu, 0x885Bu},
    {0x5374u, 0x537Bu}, {0x5382u, 0x5EE0u}, {0x5385u, 0x5EF3u}, {0x5386u, 0x6B77u}, {0x5389u, 0x53B2u},
    {0x538Bu, 0x58D3u}, {0x538Cu, 0x53ADu}, {0x53BFu, 0x7E23u}, {0x53C2u, 0x53C3u}, {0x53CCu, 0x96D9u},
    {0x53D1u, 0x767Cu}, {0x53D8u, 0x8B8Au}, {0x53E0u, 0x758Au}, {0x53F0u, 0x81FAu}, {0x53F7u, 0x865Fu},
    {0x53F9u, 0x5606u}, {0x540Eu, 0x5F8Cu}, {0x5417u, 0x55CEu}, {0x542Cu, 0x807Du}, {0x542Fu, 0x555Fu},
    {0x5458u, 0x54E1u}, {0x54CDu, 0x97FFu}, {0x5524u, 0x559Au}, {0x56E2u, 0x5718u}, {0x56EDu, 0x5712u},
    {0x56F4u, 0x570Du}, {0x56FDu, 0x570Bu}, {0x56FEu, 0x5716u}, {0x5706u, 0x5713u}, {0x5723u, 0x8056u},
    {0x573Au, 0x5834u}, {0x574Fu, 0x58DEu}, {0x5757u, 0x584Au}, {0x575Au, 0x5805u}, {0x575Bu, 0x58C7u},
    {0x57ABu, 0x588Au}, {0x58F0u, 0x8072u}, {0x5904u, 0x8655u}, {0x5907u, 0x5099u}, {0x590Du, 0x5FA9u},
    {0x591Fu, 0x5920u}, {0x5934u, 0x982Du}, {0x5B66u, 0x5B78u}, {0x5B9Eu, 0x5BE6u}, {0x5BA1u, 0x5BE9u},
    {0x5BBDu, 0x5BECu}, {0x5BF9u, 0x5C0Du}, {0x5BFCu, 0x5C0Eu}, {0x5C06u, 0x5C07u}, {0x5C1Du, 0x5617u},
    {0x5C42u, 0x5C64u}, {0x5C5Eu, 0x5C6Cu}, {0x5C81u, 0x6B72u}, {0x5E26u, 0x5E36u}, {0x5E27u, 0x5E40u},
    {0x5E2Eu, 0x5E6Bu}, {0x5E76u, 0x4E26u}, {0x5E7Fu, 0x5EE3u}, {0x5E93u, 0x5EABu}, {0x5E94u, 0x61C9u},
    {0x5E9Fu, 0x5EE2u}, {0x5F00u, 0x958Bu}, {0x5F02u, 0x7570u}, {0x5F03u, 0x68C4u}, {0x5F20u, 0x5F35u},
    {0x5F39u, 0x5F48u}, {0x5F3Au, 0x5F37u}, {0x5F52u, 0x6B78u}, {0x5F53u, 0x7576u}, {0x5F55u, 0x9304u},
    {0x5F7Bu, 0x5FB9u}, {0x5F84u, 0x5F91u}, {0x6001u, 0x614Bu}, {0x603Bu, 0x7E3Du}, {0x6052u, 0x6046u},
    {0x6076u, 0x60E1u}, {0x60ACu, 0x61F8u}, {0x613Fu, 0x9858u}, {0x620Fu, 0x6232u}, {0x6218u, 0x6230u},
    {0x6237u, 0x6236u}, {0x6267u, 0x57F7u}, {0x6269u, 0x64F4u}, {0x626Bu, 0x6383u}, {0x6270u, 0x64FEu},
    {0x62A4u, 0x8B77u}, {0x62A5u, 0x5831u}, {0x62C5u, 0x64D4u}, {0x62DFu, 0x64ECu}, {0x62E5u, 0x64C1u},
    {0x62E6u, 0x6514u}, {0x62E8u, 0x64A5u}, {0x62E9u, 0x64C7u}, {0x6302u, 0x639Bu}, {0x6321u, 0x64CBu},
    {0x6324u, 0x64E0u}, {0x6325u, 0x63EEu}, {0x635Fu, 0x640Du}, {0x6362u, 0x63DBu}, {0x636Eu, 0x64DAu},
    {0x6444u, 0x651Du}, {0x6446u, 0x64FAu}, {0x6447u, 0x6416u}, {0x6491u, 0x6490u}, {0x654Cu, 0x6575u},
    {0x6570u, 0x6578u}, {0x65ADu, 0x65B7u}, {0x65E0u, 0x7121u}, {0x65E7u, 0x820Au}, {0x65F6u, 0x6642u},
    {0x663Eu, 0x986Fu}, {0x6682u, 0x66ABu}, {0x673Au, 0x6A5Fu}, {0x6742u, 0x96DCu}, {0x6743u, 0x6B0Au},
    {0x6761u, 0x689Du}, {0x6765u, 0x4F86u}, {0x6781u, 0x6975u}, {0x6784u, 0x69CBu}, {0x67AAu, 0x69CDu},
    {0x67DCu, 0x6AC3u}, {0x6807u, 0x6A19u}, {0x680Fu, 0x6B04u}, {0x6811u, 0x6A39u}, {0x6837u, 0x6A23u},
    {0x6863u, 0x6A94u}, {0x6865u, 0x6A4Bu}, {0x68A6u, 0x5922u}, {0x68C0u, 0x6AA2u}, {0x697Cu, 0x6A13u},
    {0x6B22u, 0x6B61u}, {0x6B27u, 0x6B50u}, {0x6B8Bu, 0x6B98u}, {0x6BC1u, 0x6BC0u}, {0x6BD5u, 0x7562u},
    {0x6C14u, 0x6C23u}, {0x6C47u, 0x532Fu}, {0x6C49u, 0x6F22u}, {0x6C64u, 0x6E6Fu}, {0x6C9Fu, 0x6E9Du},
    {0x6CA1u, 0x6C92u}, {0x6CA7u, 0x6EC4u}, {0x6CEAu, 0x6DDAu}, {0x6CFDu, 0x6FA4u}, {0x6D01u, 0x6F54u},
    {0x6D12u, 0x7051u}, {0x6D45u, 0x6DFAu}, {0x6D4Bu, 0x6E2Cu}, {0x6D4Fu, 0x700Fu}, {0x6D51u, 0x6E3Eu},
    {0x6D53u, 0x6FC3u}, {0x6D82u, 0x5857u}, {0x6D9Bu, 0x6FE4u}, {0x6DA6u, 0x6F64u}, {0x6DA8u, 0x6F32u},
    {0x6E10u, 0x6F38u}, {0x6E7Eu, 0x7063u}, {0x6E7Fu, 0x6FD5u}, {0x6E83u, 0x6F70u}, {0x6EDAu, 0x6EFEu},
    {0x6EE1u, 0x6EFFu}, {0x6EE4u, 0x6FFEu}, {0x6EE9u, 0x7058u}, {0x6F5Cu, 0x6F5Bu}, {0x706Du, 0x6EC5u},
    {0x706Fu, 0x71C8u}, {0x7075u, 0x9748u}, {0x707Fu, 0x71E6u}, {0x7089u, 0x7210u}, {0x70B9u, 0x9EDEu},
    {0x70BCu, 0x7149u}, {0x70C1u, 0x720Du}, {0x70C2u, 0x721Bu}, {0x70E6u, 0x7169u}, {0x70E7u, 0x71D2u},
    {0x70EDu, 0x71B1u}, {0x7231u, 0x611Bu}, {0x7237u, 0x723Au}, {0x7275u, 0x727Du}, {0x727Au, 0x72A7u},
    {0x72B6u, 0x72C0u}, {0x72B9u, 0x7336u}, {0x72ECu, 0x7368u}, {0x72EDu, 0x72F9u}, {0x72EEu, 0x7345u},
    {0x72F1u, 0x7344u}, {0x730Eu, 0x7375u}, {0x732Au, 0x8C6Cu}, {0x732Bu, 0x8C93u}, {0x732Eu, 0x737Bu},
    {0x739Bu, 0x746Au}, {0x73AFu, 0x74B0u}, {0x73B0u, 0x73FEu}, {0x7410u, 0x7463u}, {0x7535u, 0x96FBu},
    {0x753Bu, 0x756Bu}, {0x7545u, 0x66A2u}, {0x7597u, 0x7642u}, {0x75AFu, 0x760Bu}, {0x762Bu, 0x7671u},
    {0x76B1u, 0x76BAu}, {0x76D1u, 0x76E3u}, {0x76D6u, 0x84CBu}, {0x76D7u, 0x76DCu}, {0x76D8u, 0x76E4u},
    {0x77EBu, 0x77EFu}, {0x77FFu, 0x7926u}, {0x7801u, 0x78BCu}, {0x7816u, 0x78DAu}, {0x7840u, 0x790Eu},
    {0x7855u, 0x78A9u}, {0x786Eu, 0x78BAu}, {0x788Du, 0x7919u}, {0x793Cu, 0x79AEu}, {0x7985u, 0x79AAu},
    {0x79BBu, 0x96E2u}, {0x79CDu, 0x7A2Eu}, {0x79EFu, 0x7A4Du}, {0x79F0u, 0x7A31u}, {0x7A33u, 0x7A69u},
    {0x7A77u, 0x7AAEu}, {0x7A83u, 0x7ACAu}, {0x7A8Du, 0x7AC5u}, {0x7AD6u, 0x8C4Eu}, {0x7ADEu, 0x7AF6u},
    {0x7B14u, 0x7B46u}, {0x7B51u, 0x7BC9u}, {0x7B5Bu, 0x7BE9u}, {0x7B79u, 0x7C4Cu}, {0x7B7Eu, 0x7C3Du},
    {0x7B80u, 0x7C21u}, {0x7BEEu, 0x7C43u}, {0x7C7Bu, 0x985Eu}, {0x7CAAu, 0x7CDEu}, {0x7CAEu, 0x7CE7u},
    {0x7D27u, 0x7DCAu}, {0x7EA2u, 0x7D05u}, {0x7EA6u, 0x7D04u}, {0x7EA7u, 0x7D1Au}, {0x7EAFu, 0x7D14u},
    {0x7EB3u, 0x7D0Du}, {0x7EB5u, 0x7E31u}, {0x7EB7u, 0x7D1Bu}, {0x7EB8u, 0x7D19u}, {0x7EB9u, 0x7D0Bu},
    {0x7EBDu, 0x7D10u}, {0x7EBFu, 0x7DDAu}, {0x7EC3u, 0x7DF4u}, {0x7EC4u, 0x7D44u}, {0x7EC6u, 0x7D30u},
    {0x7EC7u, 0x7E54u}, {0x7EC8u, 0x7D42u}, {0x7ECFu, 0x7D93u}, {0x7ED1u, 0x7D81u}, {0x7ED3u, 0x7D50u},
    {0x7ED5u, 0x7E5Eu}, {0x7ED8u, 0x7E6Au}, {0x7ED9u, 0x7D66u}, {0x7EDCu, 0x7D61u}, {0x7EDDu, 0x7D55u},
    {0x7EDFu, 0x7D71u}, {0x7EE7u, 0x7E7Cu}, {0x7EE9u, 0x7E3Eu}, {0x7EEAu, 0x7DD2u}, {0x7EEDu, 0x7E8Cu},
    {0x7EF4u, 0x7DADu}, {0x7F00u, 0x7DB4u}, {0x7F13u, 0x7DE9u}, {0x7F16u, 0x7DE8u}, {0x7F29u, 0x7E2Eu},
    {0x7F34u, 0x7E73u}, {0x7F51u, 0x7DB2u}, {0x7F57u, 0x7F85u}, {0x7F62u, 0x7F77u}, {0x804Cu, 0x8077u},
    {0x8054u, 0x806Fu}, {0x80DCu, 0x52DDu}, {0x80F6u, 0x81A0u}, {0x8109u, 0x8108u}, {0x810Fu, 0x81DFu},
    {0x811Au, 0x8173u}, {0x8231u, 0x8259u}, {0x8282u, 0x7BC0u}, {0x82CFu, 0x8607u}, {0x8303u, 0x7BC4u},
    {0x83B7u, 0x7372u}, {0x83B9u, 0x7469u}, {0x84DDu, 0x85CDu}, {0x8865u, 0x88DCu}, {0x886Cu, 0x896Fu},
    {0x88C5u, 0x88DDu}, {0x89C1u, 0x898Bu}, {0x89C2u, 0x89C0u}, {0x89C4u, 0x898Fu}, {0x89C6u, 0x8996u},
    {0x89C8u, 0x89BDu}, {0x89C9u, 0x89BAu}, {0x89E6u, 0x89F8u}, {0x8BA1u, 0x8A08u}, {0x8BA2u, 0x8A02u},
    {0x8BA4u, 0x8A8Du}, {0x8BA8u, 0x8A0Eu}, {0x8BA9u, 0x8B93u}, {0x8BADu, 0x8A13u}, {0x8BAEu, 0x8B70u},
    {0x8BAFu, 0x8A0Au}, {0x8BB0u, 0x8A18u}, {0x8BB2u, 0x8B1Bu}, {0x8BB8u, 0x8A31u}, {0x8BBEu, 0x8A2Du},
    {0x8BBFu, 0x8A2Au}, {0x8BC1u, 0x8B49u}, {0x8BC4u, 0x8A55u}, {0x8BC6u, 0x8B58u}, {0x8BCAu, 0x8A3Au},
    {0x8BCDu, 0x8A5Eu}, {0x8BD1u, 0x8B6Fu}, {0x8BD5u, 0x8A66u}, {0x8BDAu, 0x8AA0u}, {0x8BDDu, 0x8A71u},
    {0x8BE2u, 0x8A62u}, {0x8BE5u, 0x8A72u}, {0x8BE6u, 0x8A73u}, {0x8BEDu, 0x8A9Eu}, {0x8BEFu, 0x8AA4u},
    {0x8BF4u, 0x8AAAu}, {0x8BF7u, 0x8ACBu}, {0x8BF8u, 0x8AF8u}, {0x8BFAu, 0x8AFEu}, {0x8BFBu, 0x8B80u},
    {0x8C03u, 0x8ABFu}, {0x8C0Bu, 0x8B00u}, {0x8C22u, 0x8B1Du}, {0x8C28u, 0x8B39u}, {0x8C31u, 0x8B5Cu},
    {0x8D1Du, 0x8C9Du}, {0x8D1Eu, 0x8C9Eu}, {0x8D1Fu, 0x8CA0u}, {0x8D21u, 0x8CA2u}, {0x8D22u, 0x8CA1u},
    {0x8D23u, 0x8CACu}, {0x8D24u, 0x8CE2u}, {0x8D25u, 0x6557u}, {0x8D26u, 0x5E33u}, {0x8D27u, 0x8CA8u},
    {0x8D28u, 0x8CEAu}, {0x8D29u, 0x8CA9u}, {0x8D2Au, 0x8CAAu}, {0x8D2Du, 0x8CFCu}, {0x8D2Fu, 0x8CABu},
    {0x8D34u, 0x8CBCu}, {0x8D35u, 0x8CB4u}, {0x8D37u, 0x8CB8u}, {0x8D39u, 0x8CBBu}, {0x8D3Au, 0x8CC0u},
    {0x8D3Cu, 0x8CCAu}, {0x8D3Eu, 0x8CC8u}, {0x8D44u, 0x8CC7u}, {0x8D4Fu, 0x8CDEu}, {0x8D5Bu, 0x8CFDu},
    {0x8D5Eu, 0x8D0Au}, {0x8D60u, 0x8D08u}, {0x8D62u, 0x8D0Fu}, {0x8D76u, 0x8D95u}, {0x8D8Bu, 0x8DA8u},
    {0x8DC3u, 0x8E8Du}, {0x8F68u, 0x8ECCu}, {0x8F6Cu, 0x8F49u}, {0x8F6Fu, 0x8EDFu}, {0x8F74u, 0x8EF8u},
    {0x8F7Bu, 0x8F15u}, {0x8F7Du, 0x8F09u}, {0x8F83u, 0x8F03u}, {0x8F85u, 0x8F14u}, {0x8F88u, 0x8F29u},
    {0x8F89u, 0x8F1Du}, {0x8F91u, 0x8F2Fu}, {0x8F93u, 0x8F38u}, {0x8F96u, 0x8F44u}, {0x8FA9u, 0x8FAFu},
    {0x8FB9u, 0x908Au}, {0x8FBEu, 0x9054u}, {0x8FC1u, 0x9077u}, {0x8FC7u, 0x904Eu}, {0x8FC8u, 0x9081u},
    {0x8FD0u, 0x904Bu}, {0x8FD8u, 0x9084u}, {0x8FDBu, 0x9032u}, {0x8FDCu, 0x9060u}, {0x8FDDu, 0x9055u},
    {0x8FDEu, 0x9023u}, {0x8FDFu, 0x9072u}, {0x8FF9u, 0x8DE1u}, {0x9002u, 0x9069u}, {0x9009u, 0x9078u},
    {0x9012u, 0x905Eu}, {0x903Bu, 0x908Fu}, {0x9057u, 0x907Au}, {0x9065u, 0x9059u}, {0x90AEu, 0x90F5u},
    {0x90BBu, 0x9130u}, {0x91C7u, 0x63A1u}, {0x91CAu, 0x91CBu}, {0x9488u, 0x91DDu}, {0x949Fu, 0x9418u},
    {0x94A2u, 0x92FCu}, {0x94A5u, 0x9470u}, {0x94A9u, 0x9264u}, {0x94AEu, 0x9215u}, {0x94B1u, 0x9322u},
    {0x94BBu, 0x947Du}, {0x94C1u, 0x9435u}, {0x94C3u, 0x9234u}, {0x94C5u, 0x925Bu}, {0x94DCu, 0x9285u},
    {0x94F6u, 0x9280u}, {0x94FEu, 0x93C8u}, {0x9500u, 0x92B7u}, {0x9501u, 0x9396u}, {0x950Bu, 0x92D2u},
    {0x9519u, 0x932Fu}, {0x9526u, 0x9326u}, {0x952Eu, 0x9375u}, {0x9547u, 0x93AEu}, {0x955Cu, 0x93E1u},
    {0x957Fu, 0x9577u}, {0x95E8u, 0x9580u}, {0x95EAu, 0x9583u}, {0x95EDu, 0x9589u}, {0x95EEu, 0x554Fu},
    {0x95EFu, 0x95D6u}, {0x95F2u, 0x9592u}, {0x95F4u, 0x9593u}, {0x95F7u, 0x60B6u}, {0x95F9u, 0x9B27u},
    {0x95FBu, 0x805Eu}, {0x9601u, 0x95A3u}, {0x9605u, 0x95B1u}, {0x9614u, 0x95CAu}, {0x961Fu, 0x968Au},
    {0x9633u, 0x967Du}, {0x9634u, 0x9670u}, {0x9635u, 0x9663u}, {0x9636u, 0x968Eu}, {0x9645u, 0x969Bu},
    {0x9646u, 0x9678u}, {0x9669u, 0x96AAu}, {0x968Fu, 0x96A8u}, {0x9690u, 0x96B1u}, {0x96BEu, 0x96E3u},
    {0x96FEu, 0x9727u}, {0x9759u, 0x975Cu}, {0x97E7u, 0x97CCu}, {0x97F5u, 0x97FBu}, {0x9875u, 0x9801u},
    {0x9876u, 0x9802u}, {0x9879u, 0x9805u}, {0x987Au, 0x9806u}, {0x987Bu, 0x9808u}, {0x987Du, 0x9811u},
    {0x987Eu, 0x9867u}, {0x987Fu, 0x9813u}, {0x9881u, 0x9812u}, {0x9882u, 0x980Cu}, {0x9884u, 0x9810u},
    {0x9886u, 0x9818u}, {0x9887u, 0x9817u}, {0x9891u, 0x983Bu}, {0x9897u, 0x9846u}, {0x9898u, 0x984Cu},
    {0x989Cu, 0x984Fu}, {0x989Du, 0x984Du}, {0x98A0u, 0x985Bu}, {0x98CEu, 0x98A8u}, {0x98DEu, 0x98DBu},
    {0x996Du, 0x98EFu}, {0x996Eu, 0x98F2u}, {0x9970u, 0x98FEu}, {0x9971u, 0x98FDu}, {0x9986u, 0x9928u},
    {0x9988u, 0x994Bu}, {0x9A6Cu, 0x99ACu}, {0x9A71u, 0x9A45u}, {0x9A76u, 0x99DBu}, {0x9A7Bu, 0x99D0u},
    {0x9A7Eu, 0x99D5u}, {0x9A8Cu, 0x9A57u}, {0x9AA4u, 0x9A5Fu}, {0x9C9Cu, 0x9BAEu}, {0x9E23u, 0x9CF4u},
    {0x9EA6u, 0x9EA5u}, {0x9F50u, 0x9F4Au}, {0x9F7Fu, 0x9F52u}, {0x9F84u, 0x9F61u}, {0x9F99u, 0x9F8Du},
    {0x9F9Fu, 0x9F9Cu},
}};

std::string simplified_to_traditional(std::string_view input) {
    if (input.empty()) return {};
    std::string s(input);
    static constexpr std::pair<std::string_view, std::string_view> kPhrases[] = {
        {"设置", "設定"}, {"默认", "預設"}, {"导入", "匯入"}, {"导出", "匯出"},
        {"日志", "日誌"}, {"恢复", "恢復"}, {"重复", "重複"}, {"界面", "介面"},
        {"信息", "資訊"}, {"文件", "檔案"}, {"数据", "資料"}, {"内存", "記憶體"},
        {"菜单", "選單"}, {"社区", "社群"}, {"禁用", "停用"}, {"只读", "唯讀"},
        {"录制", "錄製"}, {"复制", "複製"}, {"游戏", "遊戲"}, {"游玩", "遊玩"},
    };
    for (const auto& [from, to] : kPhrases) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
        }
    }
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const uint8_t b0 = static_cast<uint8_t>(s[i]);
        if ((b0 & 0xF0u) == 0xE0u && i + 2 < s.size()) {
            const uint8_t b1 = static_cast<uint8_t>(s[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(s[i + 2]);
            const uint32_t cp = (static_cast<uint32_t>(b0 & 0x0Fu) << 12) |
                                (static_cast<uint32_t>(b1 & 0x3Fu) << 6) |
                                static_cast<uint32_t>(b2 & 0x3Fu);
            const auto it = std::lower_bound(
                kS2tCodepoints.begin(), kS2tCodepoints.end(), cp,
                [](const S2tCodepointPair& p, uint32_t val) { return p.sc < val; });
            if (it != kS2tCodepoints.end() && it->sc == cp) {
                const uint32_t tc = it->tc;
                out.push_back(static_cast<char>(0xE0u | ((tc >> 12) & 0x0Fu)));
                out.push_back(static_cast<char>(0x80u | ((tc >> 6) & 0x3Fu)));
                out.push_back(static_cast<char>(0x80u | (tc & 0x3Fu)));
                i += 3;
                continue;
            }
            out.append(s, i, 3);
            i += 3;
        } else {
            out.push_back(s[i]);
            ++i;
        }
    }
    return out;
}

/* UTF-8 safe display truncation counting wide CJK glyphs as 2 columns. */
std::string truncate_display(std::string_view s, size_t max_cols) {
    size_t cols = 0;
    size_t i = 0;
    size_t cut_pos = 0;
    while (i < s.size()) {
        const uint8_t c = static_cast<uint8_t>(s[i]);
        size_t clen = 1;
        size_t w = 1;
        if ((c & 0x80u) == 0) {
            clen = 1;
            w = 1;
        } else if ((c & 0xE0u) == 0xC0u) {
            clen = 2;
            w = 1;
        } else if ((c & 0xF0u) == 0xE0u) {
            clen = 3;
            w = 2;
        } else if ((c & 0xF8u) == 0xF0u) {
            clen = 4;
            w = 2;
        }
        if (i + clen > s.size()) break;
        if (cols + w > max_cols) {
            return std::string(s.substr(0, cut_pos)) + "...";
        }
        cols += w;
        i += clen;
        if (cols + 3 <= max_cols) {
            cut_pos = i;
        }
    }
    return std::string(s);
}

/* Pixel-accurate UTF-8 label fitting via Cocos getContentSize (falls back to column cap in headless mocks). */
void fit_label_width(IUiBridgePort& bridge,
                     ArkNodeHandle lbl,
                     std::string_view full_text,
                     float scale,
                     float max_px,
                     size_t fallback_cols) {
    if (lbl == kInvalidNodeHandle || full_text.empty()) return;
    bridge.set_text(lbl, full_text);
    const auto sz = bridge.get_content_size(lbl);
    if (!sz || sz->x <= 1.0f) {
        if (fallback_cols > 0) {
            const std::string trimmed = truncate_display(full_text, fallback_cols);
            if (trimmed != full_text) bridge.set_text(lbl, trimmed);
        }
        return;
    }
    const float eff_scale = scale > 0.01f ? scale : 1.0f;
    if (sz->x * eff_scale <= max_px) return;

    std::vector<size_t> bounds{0};
    for (size_t i = 0; i < full_text.size();) {
        const uint8_t c = static_cast<uint8_t>(full_text[i]);
        size_t clen = 1;
        if ((c & 0x80u) == 0) clen = 1;
        else if ((c & 0xE0u) == 0xC0u) clen = 2;
        else if ((c & 0xF0u) == 0xE0u) clen = 3;
        else if ((c & 0xF8u) == 0xF0u) clen = 4;
        if (i + clen > full_text.size()) break;
        i += clen;
        bounds.push_back(i);
    }
    if (bounds.size() <= 2) return;

    size_t lo = 1;
    size_t hi = bounds.size() - 2;
    size_t best = 1;
    while (lo <= hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const std::string cand = std::string(full_text.substr(0, bounds[mid])) + "...";
        bridge.set_text(lbl, cand);
        const auto msz = bridge.get_content_size(lbl);
        if (msz && msz->x * eff_scale <= max_px) {
            best = mid;
            lo = mid + 1;
        } else {
            if (mid == 0) break;
            hi = mid - 1;
        }
    }
    bridge.set_text(lbl, std::string(full_text.substr(0, bounds[best])) + "...");
}

ButtonPressCallback make_press_feedback(IUiBridgePort* bridge,
                                                            ArkNodeHandle bg,
                                                            ArkNodeHandle lbl,
                                                            float bg_sx,
                                                            float bg_sy,
                                                            float lbl_scale) {
    return [bridge, bg, lbl, bg_sx, bg_sy, lbl_scale](bool pressed) {
        if (!bridge) return;
        const float k = pressed ? 0.94f : 1.0f;
        if (bg != kInvalidNodeHandle && bridge->is_valid(bg)) {
            bridge->set_scale(bg, bg_sx * k, bg_sy * k);
        }
        if (lbl != kInvalidNodeHandle && bridge->is_valid(lbl)) {
            bridge->set_scale(lbl, lbl_scale * k, lbl_scale * k);
        }
    };
}

} // namespace

SettingsUiInjector::SettingsUiInjector(ISettingsPort& registry,
                                       IUiBridgePort& bridge,
                                       ITouchRouterPort* touch,
                                       core::ILogger* logger)
    : registry_(registry), bridge_(bridge), touch_(touch), logger_(logger) {}

SettingsUiInjector::~SettingsUiInjector() {
    close_modal();
    if (touch_ && entry_btn_touch_id_ != 0) {
        touch_->unregister_button(entry_btn_touch_id_);
        entry_btn_touch_id_ = 0;
    }
    if (entry_lbl_ != kInvalidNodeHandle && bridge_.is_valid(entry_lbl_)) {
        bridge_.remove_node(entry_lbl_);
    }
    if (entry_btn_ != kInvalidNodeHandle && bridge_.is_valid(entry_btn_)) {
        bridge_.remove_node(entry_btn_);
    }
    entry_lbl_ = kInvalidNodeHandle;
    entry_btn_ = kInvalidNodeHandle;
}

DesignRect SettingsUiInjector::base_rect_to_design(float lx, float ly, float lw, float lh) const noexcept {
    const float dx = base_cx_ + (lx - base_w_ * 0.5f) * panel_scale_;
    const float dy = base_cy_ + (ly - base_h_ * 0.5f) * panel_scale_;
    return DesignRect{dx, dy, lw * panel_scale_, lh * panel_scale_};
}

void SettingsUiInjector::on_scene_enter(std::string_view scene_name, ArkNodeHandle root_handle) {
    if (scene_name != "SettingsLayerV2" || root_handle == kInvalidNodeHandle) return;

    // Clean any stale state from a prior settings layer visit
    if (settings_root_ != kInvalidNodeHandle) {
        on_scene_exit(scene_name, settings_root_);
    }

    if (!native_settings_button_enabled_ || registry_.item_count() == 0) {
        return;
    }

    settings_root_ = root_handle;
    settings_scene_ptr_ = bridge_.owner_scene_of(root_handle);

    const VisibleRect vr = bridge_.get_visible_rect();
    const float btn_w = std::clamp(vr.width * 0.140f, 152.0f, 192.0f);
    const float btn_h = std::clamp(btn_w * (76.0f / 224.0f), 46.0f, 58.0f);
    const float bx = vr.origin_x + vr.width - btn_w * 0.5f - 28.0f;
    const float by = vr.origin_y + btn_h * 0.5f + 16.0f;

    // Attach entry button to DialogLayerV2's animated content container (+0x2F0) so its
    // fade/scale open & close animations stay 100% locked-step with the native Settings dialog!
    ArkNodeHandle entry_parent = settings_root_;
    float local_bx = bx;
    float local_by = by;
    ArkNodeHandle dialog_container = bridge_.get_dialog_v2_content_container(settings_root_);
    if (dialog_container != kInvalidNodeHandle) {
        const auto cpos = bridge_.get_position(dialog_container);
        const auto csz  = bridge_.get_content_size(dialog_container);
        const auto canc = bridge_.get_anchor(dialog_container);
        if (cpos && csz && csz->x > 100.0f && csz->y > 100.0f) {
            const Vec2f a = canc.value_or(Vec2f{0.5f, 0.5f});
            const float origin_x = cpos->x - a.x * csz->x;
            const float origin_y = cpos->y - a.y * csz->y;
            entry_parent = dialog_container;
            local_bx = bx - origin_x;
            local_by = by - origin_y;
        }
    }

    // Prefer native ui::Button (zero TouchRouter dependency); fall back to Sprite + TouchRouter
    entry_btn_ = bridge_.create_native_button(
        kOwnerId,
        entry_parent,
        "img/1080/ark_mod_manager/btn_primary.png",
        "img/1080/ark_mod_manager/btn_primary_pressed.png",
        180,
        [this]() { open_modal(); });

    if (entry_btn_ == kInvalidNodeHandle) {
        entry_btn_ = bridge_.create_sprite(kOwnerId, entry_parent, "layouts/dialog/dialogtop.png", 180);
        if (entry_btn_ != kInvalidNodeHandle && touch_) {
            entry_btn_touch_id_ = touch_->register_button(
                kOwnerId,
                settings_scene_ptr_,
                entry_btn_,
                DesignRect{bx, by, btn_w, btn_h},
                false,
                [this]() {
                    bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                    open_modal();
                });
        }
    }

    if (entry_btn_ != kInvalidNodeHandle) {
        bridge_.set_anchor(entry_btn_, 0.5f, 0.5f);
        bridge_.set_cascade_opacity(entry_btn_, true);
        bridge_.size_sprite(entry_btn_, btn_w, btn_h);
        bridge_.set_position(entry_btn_, local_bx, local_by);

        // Attach label as sibling on the same animated container so typography never distorts
        entry_lbl_ = bridge_.create_label(kOwnerId, entry_parent, localize_text("Mod 设定"), 0.56f, 181);
        if (entry_lbl_ != kInvalidNodeHandle) {
            bridge_.set_anchor(entry_lbl_, 0.5f, 0.5f);
            bridge_.set_position(entry_lbl_, local_bx, local_by);
            bridge_.set_color(entry_lbl_, kColWhite);
        }
    }
}

void SettingsUiInjector::on_scene_exit(std::string_view scene_name, ArkNodeHandle root_handle) {
    if (modal_open_) {
        void* exiting_scene = (root_handle != kInvalidNodeHandle) ? bridge_.owner_scene_of(root_handle) : nullptr;
        if (root_handle == kInvalidNodeHandle ||
            root_handle == modal_host_root_ ||
            (exiting_scene != nullptr && exiting_scene == modal_scene_ptr_)) {
            close_modal(false);
        }
    }
    if (scene_name != "SettingsLayerV2") return;
    if (modal_open_ && modal_target_ == SettingTarget::NativeSettings) {
        close_modal(false);
    }
    if (touch_ && entry_btn_touch_id_ != 0) {
        touch_->unregister_button(entry_btn_touch_id_);
        entry_btn_touch_id_ = 0;
    }
    if (entry_lbl_ != kInvalidNodeHandle && bridge_.is_valid(entry_lbl_)) {
        bridge_.remove_node(entry_lbl_);
    }
    if (entry_btn_ != kInvalidNodeHandle && bridge_.is_valid(entry_btn_)) {
        bridge_.remove_node(entry_btn_);
    }
    entry_lbl_ = kInvalidNodeHandle;
    entry_btn_ = kInvalidNodeHandle;
    settings_root_ = kInvalidNodeHandle;
    settings_scene_ptr_ = nullptr;
}

void SettingsUiInjector::unregister_mod(std::string_view mod_id) {
    if (modal_open_ && modal_target_ == SettingTarget::ModConfig && modal_mod_id_ == mod_id) {
        close_modal(false);
    }
}

void SettingsUiInjector::set_active_category(std::string_view category_id) {
    active_category_ = std::string(category_id);
    submenu_stack_.clear();
    scroll_offset_ = 0.0f;
    if (modal_open_) {
        rebuild_tabs();
        rebuild_rows();
    }
}

void SettingsUiInjector::refresh() {
    if (web_modal_handle_ != 0 && webview_ && webview_->is_open(web_modal_handle_)) {
        (void)webview_->post_message(web_modal_handle_, "settings:refresh", "{}");
        return;
    }
    if (!modal_open_) return;
    rebuild_tabs();
    rebuild_rows();
}

bool SettingsUiInjector::open_submenu(std::string_view submenu_id, std::string_view title) {
    if (!modal_open_ || submenu_id.empty()) return false;
    if (!submenu_stack_.empty() && submenu_stack_.back().id == submenu_id) {
        refresh();
        return true;
    }
    if (submenu_stack_.size() >= 4) return false;
    submenu_stack_.push_back(SubmenuFrame{
        std::string(submenu_id),
        title.empty() ? std::string(submenu_id) : std::string(title),
        scroll_offset_,
    });
    scroll_offset_ = 0.0f;
    rebuild_tabs();
    rebuild_rows();
    return true;
}

bool SettingsUiInjector::go_back() {
    if (!modal_open_ || submenu_stack_.empty()) return false;
    scroll_offset_ = submenu_stack_.back().saved_scroll;
    submenu_stack_.pop_back();
    rebuild_tabs();
    rebuild_rows();
    return true;
}

std::string SettingsUiInjector::current_submenu() const {
    return submenu_stack_.empty() ? std::string{} : submenu_stack_.back().id;
}

std::string SettingsUiInjector::localize_text(std::string_view text) const {
    if (text.empty() || !locale_provider_) return std::string(text);
    if (is_traditional_chinese_locale(locale_provider_())) {
        return simplified_to_traditional(text);
    }
    return std::string(text);
}

bool SettingsUiInjector::is_modal_open() const noexcept {
    if (modal_open_) return true;
    return web_modal_handle_ != 0 && webview_ && webview_->is_open(web_modal_handle_);
}

bool SettingsUiInjector::open_modal() {
    if (prefer_webview_ && webview_ && webview_->is_backend_available()) {
        if (is_modal_open()) close_modal(false);
        WebSettingsOpenOptions opts;
        opts.target = SettingTarget::NativeSettings;
        opts.title = "ArkModLoader · Mod 设定";
        opts.file_picker = file_pick_handler_;
        opts.localize_text = [this](std::string_view s) { return localize_text(s); };
        opts.on_close = [this]() {
            web_modal_handle_ = 0;
            modal_mod_id_.clear();
            modal_target_ = SettingTarget::NativeSettings;
        };
        const auto res = open_web_settings_view(*webview_, registry_, std::move(opts));
        if (res.handle != 0) {
            web_modal_handle_ = res.handle;
            modal_target_ = SettingTarget::NativeSettings;
            modal_mod_id_.clear();
            return true;
        }
    }
    return open_modal_internal(settings_root_, SettingTarget::NativeSettings, {},
                               "ArkModLoader · Mod 设定", nullptr);
}

bool SettingsUiInjector::open_mod_config(std::string_view mod_id,
                                         ArkNodeHandle parent_root,
                                         std::string_view display_name,
                                         std::function<void()> on_close) {
    if (mod_id.empty() || !registry_.has_mod_config(mod_id)) return false;
    if (is_modal_open()) close_modal(false);
    const std::string title =
        (display_name.empty() ? std::string(mod_id) : std::string(display_name)) + " · 配置";

    if (prefer_webview_ && webview_ && webview_->is_backend_available()) {
        auto close_cb = on_close;
        WebSettingsOpenOptions opts;
        opts.target = SettingTarget::ModConfig;
        opts.mod_id = std::string(mod_id);
        opts.title = title;
        opts.file_picker = file_pick_handler_;
        opts.localize_text = [this](std::string_view s) { return localize_text(s); };
        opts.on_close = [this, cb = std::move(close_cb)]() mutable {
            web_modal_handle_ = 0;
            modal_mod_id_.clear();
            modal_target_ = SettingTarget::NativeSettings;
            if (cb) {
                auto fn = std::move(cb);
                fn();
            }
        };
        const auto res = open_web_settings_view(*webview_, registry_, std::move(opts));
        if (res.handle != 0) {
            web_modal_handle_ = res.handle;
            modal_target_ = SettingTarget::ModConfig;
            modal_mod_id_ = std::string(mod_id);
            return true;
        }
    }
    return open_modal_internal(parent_root, SettingTarget::ModConfig, mod_id, title, std::move(on_close));
}

bool SettingsUiInjector::open_modal_internal(ArkNodeHandle host_root,
                                             SettingTarget target,
                                             std::string_view mod_id,
                                             std::string_view header_title,
                                             std::function<void()> on_close) {
    if (modal_open_) return true;
    if (host_root == kInvalidNodeHandle || !bridge_.is_valid(host_root)) return false;

    modal_host_root_ = host_root;
    modal_scene_ptr_ = bridge_.owner_scene_of(host_root);
    modal_target_ = target;
    modal_mod_id_ = std::string(mod_id);
    modal_on_close_ = std::move(on_close);
    active_category_.clear();
    submenu_stack_.clear();

    const VisibleRect vr = bridge_.get_visible_rect();
    const float cx = vr.origin_x + vr.width * 0.5f;
    const float cy = vr.origin_y + vr.height * 0.5f;

    // 1. Translucent dark scrim covering full visible rect
    ArkNodeHandle dim = bridge_.create_draw_node(kOwnerId, host_root, 200);
    if (dim != kInvalidNodeHandle) {
        bridge_.draw_solid_rect(dim, vr.origin_x - 20.0f, vr.origin_y - 20.0f,
                                vr.width + 40.0f, vr.height + 40.0f, Color4u8{12, 10, 22, 168});
        modal_nodes_.push_back(dim);
    }

    // 2. Unified centered Arcaea dialog container (`dialogbase.png`, 801x691)
    //    Matches `ark.mod_manager`: all children live in `panel_base_` local space.
    panel_base_ = bridge_.create_sprite(kOwnerId, host_root, "layouts/dialog/dialogbase.png", 201);
    if (panel_base_ == kInvalidNodeHandle) {
        clear_modal_nodes();
        modal_host_root_ = kInvalidNodeHandle;
        modal_scene_ptr_ = nullptr;
        modal_mod_id_.clear();
        modal_on_close_ = nullptr;
        return false;
    }
    modal_nodes_.push_back(panel_base_);

    auto base_sz = bridge_.get_content_size(panel_base_);
    base_w_ = (base_sz && base_sz->x > 200.0f) ? base_sz->x : 801.0f;
    base_h_ = (base_sz && base_sz->y > 200.0f) ? base_sz->y : 691.0f;

    // `dialogtop.png` (801x159) has 28px chamfered bevel + 46px solid plum band (74px opaque) + 85px drop shadow.
    // Overhang = 72du places the chamfered top cleanly above `dialogbase`'s square top corners.
    const float top_overhang = 72.0f;
    const float total_panel_h = base_h_ + top_overhang;
    panel_scale_ = std::clamp(
        std::min({0.84f, (vr.width - 44.0f) / base_w_, (vr.height - 48.0f) / total_panel_h}),
        0.42f, 1.0f);
    base_cx_ = cx;
    base_cy_ = cy - top_overhang * 0.5f * panel_scale_;

    bridge_.set_anchor(panel_base_, 0.5f, 0.5f);
    bridge_.set_position(panel_base_, base_cx_, base_cy_);
    bridge_.set_scale(panel_base_, panel_scale_, panel_scale_);

    // 3. Native dark-plum header banner (`dialogtop.png`) flush with `panel_base_` outer border
    ArkNodeHandle top_bar = bridge_.create_sprite(kOwnerId, panel_base_, "layouts/dialog/dialogtop.png", 10);
    if (top_bar != kInvalidNodeHandle) {
        bridge_.set_anchor(top_bar, 0.5f, 1.0f);
        bridge_.set_position(top_bar, base_w_ * 0.5f, base_h_ + top_overhang);
        auto top_sz = bridge_.get_content_size(top_bar);
        const float target_tw = base_w_ + 4.0f;
        if (top_sz && top_sz->x > 1.0f && top_sz->y > 1.0f) {
            bridge_.size_sprite(top_bar, target_tw, top_sz->y * (target_tw / top_sz->x));
        }
    }

    const std::string loc_header = localize_text(header_title);
    ArkNodeHandle title = bridge_.create_label(
        kOwnerId, panel_base_, loc_header, 0.86f, 15);
    if (title != kInvalidNodeHandle) {
        bridge_.set_anchor(title, 0.5f, 0.5f);
        bridge_.set_position(title, base_w_ * 0.5f, base_h_ + 35.0f);
        bridge_.set_color(title, kColWhite);
        fit_label_width(bridge_, title, loc_header, 0.86f, base_w_ - 80.0f, 32);
    }

    // 4. Fixed list viewport geometry + dividers + scrollbar track/thumb
    list_top_ = base_h_ - 98.0f;
    list_bot_ = 104.0f;
    const float vp_h = std::max(80.0f, list_top_ - list_bot_);
    const float vp_cy = list_bot_ + vp_h * 0.5f;

    ArkNodeHandle div_top = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 10);
    if (div_top != kInvalidNodeHandle) {
        bridge_.set_anchor(div_top, 0.5f, 0.5f);
        bridge_.set_position(div_top, base_w_ * 0.5f, list_top_ + 4.0f);
        bridge_.size_sprite(div_top, base_w_ - 56.0f, 2.0f);
        bridge_.set_color(div_top, kColDivider);
        bridge_.set_opacity(div_top, 135);
    }
    ArkNodeHandle div_bot = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 10);
    if (div_bot != kInvalidNodeHandle) {
        bridge_.set_anchor(div_bot, 0.5f, 0.5f);
        bridge_.set_position(div_bot, base_w_ * 0.5f, list_bot_ - 4.0f);
        bridge_.size_sprite(div_bot, base_w_ - 56.0f, 2.0f);
        bridge_.set_color(div_bot, kColDivider);
        bridge_.set_opacity(div_bot, 135);
    }

    scroll_vp_ = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 5);
    if (scroll_vp_ != kInvalidNodeHandle) {
        bridge_.set_anchor(scroll_vp_, 0.5f, 0.5f);
        bridge_.set_position(scroll_vp_, base_w_ * 0.5f, vp_cy);
        bridge_.size_sprite(scroll_vp_, base_w_ - 44.0f, vp_h);
        bridge_.set_opacity(scroll_vp_, 0);
    }

    scrollbar_track_ = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 18);
    if (scrollbar_track_ != kInvalidNodeHandle) {
        bridge_.set_anchor(scrollbar_track_, 0.5f, 0.5f);
        bridge_.set_position(scrollbar_track_, base_w_ - 14.0f, vp_cy);
        bridge_.size_sprite(scrollbar_track_, 5.0f, std::max(24.0f, vp_h - 16.0f));
        bridge_.set_color(scrollbar_track_, kColDivider);
        bridge_.set_opacity(scrollbar_track_, 65);
        bridge_.set_visible(scrollbar_track_, false);
    }
    scrollbar_thumb_ = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 19);
    if (scrollbar_thumb_ != kInvalidNodeHandle) {
        bridge_.set_anchor(scrollbar_thumb_, 0.5f, 0.5f);
        bridge_.set_position(scrollbar_thumb_, base_w_ - 14.0f, vp_cy);
        bridge_.size_sprite(scrollbar_thumb_, 5.0f, 48.0f);
        bridge_.set_color(scrollbar_thumb_, kColAccentAction);
        bridge_.set_opacity(scrollbar_thumb_, 185);
        bridge_.set_visible(scrollbar_thumb_, false);
    }

    // 5. Footer close button inside `panel_base_`
    const float close_w = 216.0f;
    const float close_h = 46.0f;
    const float close_x = base_w_ * 0.5f;
    const float close_y = 54.0f;
    ArkNodeHandle close_bg = bridge_.create_sprite(kOwnerId, panel_base_,
                                                   "img/1080/ark_mod_manager/footer_secondary.png", 25);
    bool close_fallback = false;
    if (close_bg == kInvalidNodeHandle) {
        close_bg = bridge_.create_sprite(kOwnerId, panel_base_, "layouts/dialog/dialogtop.png", 25);
        close_fallback = true;
    }
    if (close_bg != kInvalidNodeHandle) {
        bridge_.set_anchor(close_bg, 0.5f, 0.5f);
        bridge_.size_sprite(close_bg, close_w, close_h);
        bridge_.set_position(close_bg, close_x, close_y);
        auto close_sc = bridge_.get_scale(close_bg);
        const float csx = close_sc ? close_sc->x : 1.0f;
        const float csy = close_sc ? close_sc->y : 1.0f;

        ArkNodeHandle close_lbl = bridge_.create_label(kOwnerId, panel_base_, localize_text("关闭"), 0.66f, 27);
        if (close_lbl != kInvalidNodeHandle) {
            bridge_.set_anchor(close_lbl, 0.5f, 0.5f);
            bridge_.set_position(close_lbl, close_x, close_y);
            bridge_.set_color(close_lbl, close_fallback ? kColWhite : kColInkPrimary);
        }

        if (touch_) {
            const uint64_t bid = touch_->register_button(
                kOwnerId,
                modal_scene_ptr_,
                close_bg,
                base_rect_to_design(close_x, close_y, close_w, close_h),
                true,
                [this]() {
                    bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                    close_modal(true);
                },
                make_press_feedback(&bridge_, close_bg, close_lbl, csx, csy, 0.66f));
            if (bid != 0) modal_touch_ids_.push_back(bid);
        }
    }

    // 6. Register modal touch capture + zero-allocation scroll region
    if (touch_) {
        touch_->push_modal(kModalId, modal_scene_ptr_);
        scroll_area_id_ = touch_->register_scroll_area(
            kOwnerId,
            modal_scene_ptr_,
            scroll_vp_,
            base_rect_to_design(base_w_ * 0.5f, vp_cy, base_w_ - 44.0f, vp_h),
            true,
            [this](float delta_y) {
                if (max_scroll_ <= 0.5f) return;
                const float local_dy = delta_y / std::max(0.1f, panel_scale_);
                const float next = std::clamp(scroll_offset_ + local_dy, 0.0f, max_scroll_);
                if (std::fabs(next - scroll_offset_) > 0.25f) {
                    scroll_offset_ = next;
                    layout_rows();
                }
            });
    }

    scroll_offset_ = 0.0f;
    modal_open_ = true;
    rebuild_tabs();
    rebuild_rows();
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "SettingsUI",
                     (modal_target_ == SettingTarget::ModConfig
                          ? ("Opened private Mod Config modal for '" + modal_mod_id_ + "' (")
                          : std::string("Opened Mod Settings modal (")) +
                         std::to_string(rendered_rows_) + " visible row(s))");
    }
    return true;
}

void SettingsUiInjector::rebuild_tabs() {
    clear_tab_nodes();
    if (!modal_open_ || panel_base_ == kInvalidNodeHandle || !bridge_.is_valid(panel_base_)) return;

    // Submenu header bar: "< 返回" button + submenu title breadcrumb
    if (!submenu_stack_.empty()) {
        const float tab_y = base_h_ - 38.0f;
        const float back_w = 120.0f;
        const float back_h = 34.0f;
        const float back_x = 96.0f;
        ArkNodeHandle back_btn = bridge_.create_sprite(
            kOwnerId, panel_base_, "img/1080/ark_mod_manager/btn_secondary.png", 14);
        float bsx = 1.0f, bsy = 1.0f;
        if (back_btn != kInvalidNodeHandle) {
            bridge_.set_anchor(back_btn, 0.5f, 0.5f);
            bridge_.size_sprite(back_btn, back_w, back_h);
            bridge_.set_position(back_btn, back_x, tab_y);
            if (auto sc = bridge_.get_scale(back_btn)) {
                bsx = sc->x;
                bsy = sc->y;
            }
            tab_nodes_.push_back(back_btn);
        }
        const float back_lbl_scale = 0.56f;
        ArkNodeHandle back_lbl = bridge_.create_label(kOwnerId, panel_base_, "< 返回", back_lbl_scale, 16);
        if (back_lbl != kInvalidNodeHandle) {
            bridge_.set_anchor(back_lbl, 0.5f, 0.5f);
            bridge_.set_position(back_lbl, back_x, tab_y);
            bridge_.set_color(back_lbl, kColInkPrimary);
            tab_nodes_.push_back(back_lbl);
        }
        if (touch_) {
            const uint64_t bid = touch_->register_button(
                kOwnerId,
                modal_scene_ptr_,
                back_btn,
                base_rect_to_design(back_x, tab_y, back_w, back_h),
                true,
                [this]() {
                    bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                    go_back();
                },
                make_press_feedback(&bridge_, back_btn, back_lbl, bsx, bsy, back_lbl_scale));
            if (bid != 0) tab_touch_ids_.push_back(bid);
        }

        ArkNodeHandle crumb_lbl = bridge_.create_label(
            kOwnerId, panel_base_, truncate_display(localize_text(submenu_stack_.back().title), 26), 0.64f, 16);
        if (crumb_lbl != kInvalidNodeHandle) {
            bridge_.set_anchor(crumb_lbl, 0.5f, 0.5f);
            bridge_.set_position(crumb_lbl, base_w_ * 0.5f + 40.0f, tab_y);
            bridge_.set_color(crumb_lbl, kColAccentAction);
            tab_nodes_.push_back(crumb_lbl);
        }

        subtitle_lbl_ = bridge_.create_label(kOwnerId, panel_base_, "", 0.50f, 14);
        if (subtitle_lbl_ != kInvalidNodeHandle) {
            bridge_.set_anchor(subtitle_lbl_, 0.5f, 0.5f);
            bridge_.set_position(subtitle_lbl_, base_w_ * 0.5f, base_h_ - 74.0f);
            bridge_.set_color(subtitle_lbl_, kColInkMuted);
            tab_nodes_.push_back(subtitle_lbl_);
        }
        return;
    }

    // Collect non-empty registered categories for the active target (root level)
    std::vector<SettingCategorySpec> non_empty;
    if (modal_target_ == SettingTarget::ModConfig) {
        for (const auto& cat : registry_.mod_categories(modal_mod_id_)) {
            if (!registry_.mod_item_snapshots_in_submenu(modal_mod_id_, cat.id, "").empty()) {
                non_empty.push_back(cat);
            }
        }
    } else {
        for (const auto& cat : registry_.categories()) {
            if (!registry_.all_item_snapshots_in_submenu(cat.id, "").empty()) {
                non_empty.push_back(cat);
            }
        }
    }

    if (!active_category_.empty()) {
        const bool exists = std::any_of(non_empty.begin(), non_empty.end(),
                                        [&](const SettingCategorySpec& c) { return c.id == active_category_; });
        if (!exists) active_category_.clear();
    }

    if (non_empty.size() >= 2) {
        struct TabDef {
            std::string id;
            std::string label;
        };
        std::vector<TabDef> tabs;
        tabs.push_back({"", "全部"});
        for (const auto& c : non_empty) {
            if (tabs.size() >= 6) break;
            tabs.push_back({c.id, c.label.empty() ? c.id : c.label});
        }

        const float usable_w = base_w_ - 64.0f;
        const float gap = 10.0f;
        const float tab_h = 34.0f;
        const float tab_y = base_h_ - 38.0f;
        const float count_f = static_cast<float>(tabs.size());
        const float tab_w = std::min(144.0f, (usable_w - gap * (count_f - 1.0f)) / count_f);
        const float total_w = tab_w * count_f + gap * (count_f - 1.0f);
        const float start_x = base_w_ * 0.5f - total_w * 0.5f + tab_w * 0.5f;

        for (size_t i = 0; i < tabs.size(); ++i) {
            const bool active = (tabs[i].id == active_category_);
            const float tx = start_x + static_cast<float>(i) * (tab_w + gap);
            const char* tex = active ? "img/1080/ark_mod_manager/btn_primary.png"
                                     : "img/1080/ark_mod_manager/btn_secondary.png";
            ArkNodeHandle btn = bridge_.create_sprite(kOwnerId, panel_base_, tex, 14);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, tab_w, tab_h);
                bridge_.set_position(btn, tx, tab_y);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                tab_nodes_.push_back(btn);
            }

            const float lbl_scale = 0.54f;
            ArkNodeHandle lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(localize_text(tabs[i].label), 10), lbl_scale, 16);
            if (lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(lbl, 0.5f, 0.5f);
                bridge_.set_position(lbl, tx, tab_y);
                bridge_.set_color(lbl, active ? kColWhite : kColInkPrimary);
                tab_nodes_.push_back(lbl);
            }

            if (touch_) {
                const std::string target_cat = tabs[i].id;
                const uint64_t bid = touch_->register_button(
                    kOwnerId,
                    modal_scene_ptr_,
                    btn,
                    base_rect_to_design(tx, tab_y, tab_w, tab_h),
                    true,
                    [this, target_cat]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (active_category_ != target_cat) {
                            active_category_ = target_cat;
                            scroll_offset_ = 0.0f;
                            rebuild_tabs();
                            rebuild_rows();
                        }
                    },
                    make_press_feedback(&bridge_, btn, lbl, sx, sy, lbl_scale));
                if (bid != 0) tab_touch_ids_.push_back(bid);
            }
        }

        subtitle_lbl_ = bridge_.create_label(kOwnerId, panel_base_, "", 0.50f, 14);
        if (subtitle_lbl_ != kInvalidNodeHandle) {
            bridge_.set_anchor(subtitle_lbl_, 0.5f, 0.5f);
            bridge_.set_position(subtitle_lbl_, base_w_ * 0.5f, base_h_ - 74.0f);
            bridge_.set_color(subtitle_lbl_, kColInkMuted);
            tab_nodes_.push_back(subtitle_lbl_);
        }
    } else {
        subtitle_lbl_ = bridge_.create_label(kOwnerId, panel_base_, "", 0.60f, 14);
        if (subtitle_lbl_ != kInvalidNodeHandle) {
            bridge_.set_anchor(subtitle_lbl_, 0.5f, 0.5f);
            bridge_.set_position(subtitle_lbl_, base_w_ * 0.5f, base_h_ - 52.0f);
            bridge_.set_color(subtitle_lbl_, kColInkPrimary);
            tab_nodes_.push_back(subtitle_lbl_);
        }
    }
}

void SettingsUiInjector::update_subtitle(size_t item_count) {
    if (subtitle_lbl_ == kInvalidNodeHandle || !bridge_.is_valid(subtitle_lbl_)) return;
    std::string text = "共 " + std::to_string(item_count) + " 项设定";
    if (max_scroll_ > 0.5f) {
        text += "  |  上下滑动列表浏览";
    }
    text += "  |  更改自动保存";
    bridge_.set_text(subtitle_lbl_, localize_text(text));
}

void SettingsUiInjector::rebuild_rows() {
    clear_row_nodes();
    if (!modal_open_ || panel_base_ == kInvalidNodeHandle || !bridge_.is_valid(panel_base_)) return;

    const bool is_mod_cfg = (modal_target_ == SettingTarget::ModConfig);
    const std::string mod_id = modal_mod_id_;
    const std::string cur_sub = current_submenu();
    const std::string cat_filter = cur_sub.empty() ? active_category_ : std::string{};
    const auto items = is_mod_cfg ? registry_.mod_item_snapshots_in_submenu(mod_id, cat_filter, cur_sub)
                                  : registry_.all_item_snapshots_in_submenu(cat_filter, cur_sub);
    const float vp_h = std::max(80.0f, list_top_ - list_bot_);
    const float total_h = static_cast<float>(items.size()) * kRowStep + 12.0f;
    max_scroll_ = std::max(0.0f, total_h - vp_h);
    scroll_offset_ = std::clamp(scroll_offset_, 0.0f, max_scroll_);
    update_subtitle(items.size());

    if (items.empty()) {
        ArkNodeHandle empty_lbl = bridge_.create_label(kOwnerId, panel_base_, localize_text("暂无已注册的 Mod 设定"), 0.62f, 16);
        if (empty_lbl != kInvalidNodeHandle) {
            bridge_.set_anchor(empty_lbl, 0.5f, 0.5f);
            bridge_.set_position(empty_lbl, base_w_ * 0.5f, (list_top_ + list_bot_) * 0.5f);
            bridge_.set_color(empty_lbl, kColInkMuted);
            row_nodes_.push_back(empty_lbl);
        }
        if (scrollbar_track_ != kInvalidNodeHandle && bridge_.is_valid(scrollbar_track_)) {
            bridge_.set_visible(scrollbar_track_, false);
        }
        if (scrollbar_thumb_ != kInvalidNodeHandle && bridge_.is_valid(scrollbar_thumb_)) {
            bridge_.set_visible(scrollbar_thumb_, false);
        }
        return;
    }

    const float card_x = base_w_ * 0.5f;
    const float accent_x = 44.0f;
    const float text_x = 62.0f;
    const float right_edge = card_x + kRowW * 0.5f - 18.0f;
    const float first_row_y = list_top_ - 42.0f;

    row_visuals_.reserve(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& snap = items[i];
        const float ry = first_row_y - static_cast<float>(i) * kRowStep + scroll_offset_;
        RowVisual rv{};
        rv.card_x = card_x;
        rv.accent_x = accent_x;
        rv.title_x = text_x;
        rv.desc_x = text_x;
        rv.has_desc = !snap.spec.description.empty();

        // 1. Row frosted card background (Header renders a sleek section banner without card chrome)
        const bool is_header = (snap.spec.type == SettingControlType::Header);
        if (is_header) {
            ArkNodeHandle bar = bridge_.create_sprite(kOwnerId, panel_base_, "img/white.png", 12);
            if (bar != kInvalidNodeHandle) {
                bridge_.set_anchor(bar, 0.5f, 0.5f);
                bridge_.size_sprite(bar, kRowW, 44.0f);
                bridge_.set_color(bar, kColDivider);
                bridge_.set_opacity(bar, 42);
                rv.card = bar;
                row_nodes_.push_back(bar);
            }
        } else {
            ArkNodeHandle card = bridge_.create_sprite(kOwnerId, panel_base_,
                                                       "img/1080/ark_mod_manager/mod_row_card.png", 12);
            if (card == kInvalidNodeHandle) {
                card = bridge_.create_draw_node(kOwnerId, panel_base_, 12);
                if (card != kInvalidNodeHandle) {
                    bridge_.draw_solid_rect(card, -kRowW * 0.5f, -kRowH * 0.5f, kRowW, kRowH,
                                            Color4u8{246, 244, 252, 240});
                }
            } else {
                bridge_.set_anchor(card, 0.5f, 0.5f);
                bridge_.size_sprite(card, kRowW, kRowH);
            }
            if (card != kInvalidNodeHandle) {
                rv.card = card;
                row_nodes_.push_back(card);
            }
        }

        // 2. Left status accent gem
        Color3u8 accent_col = kColAccentAction;
        if (snap.spec.type == SettingControlType::Toggle) {
            accent_col = (snap.cur_option != 0) ? kColAccentOn : kColAccentOff;
        } else if (snap.spec.type == SettingControlType::Slider ||
                   snap.spec.type == SettingControlType::TextInput ||
                   snap.spec.type == SettingControlType::FilePicker) {
            accent_col = kColAccentSlider;
        } else if (snap.spec.type == SettingControlType::TextDisplay) {
            accent_col = kColInkMuted;
        } else if (is_header) {
            accent_col = kColAccentAction;
        }
        ArkNodeHandle accent = bridge_.create_sprite(kOwnerId, panel_base_,
                                                     "img/1080/ark_mod_manager/mod_status_gem.png", 14);
        if (accent != kInvalidNodeHandle) {
            bridge_.set_anchor(accent, 0.5f, 0.5f);
            bridge_.size_sprite(accent, 6.0f, is_header ? 28.0f : 44.0f);
            bridge_.set_color(accent, accent_col);
            rv.accent = accent;
            row_nodes_.push_back(accent);
        }

        // 3. Title + optional description (left-aligned, pixel-accurate width fitting)
        const float ctrl_reserved_w =
            is_header                                             ? 12.0f
            : (snap.spec.type == SettingControlType::Slider)      ? 192.0f
            : (snap.spec.type == SettingControlType::TextDisplay) ? 204.0f
            : (snap.spec.type == SettingControlType::TextInput ||
               snap.spec.type == SettingControlType::FilePicker)  ? 182.0f
                                                                  : 150.0f;
        const float text_max_px = std::max(220.0f, (right_edge - ctrl_reserved_w) - text_x - 12.0f);
        const size_t max_text_cols = is_header ? 44u : ((snap.spec.type == SettingControlType::Slider) ? 28u : 34u);
        const std::string display_title = localize_text(
            (!is_header && snap.spec.requires_restart) ? (snap.spec.title + " [需重启]") : snap.spec.title);
        const float title_scale = is_header ? 0.68f : 0.66f;
        ArkNodeHandle title_lbl = bridge_.create_label(
            kOwnerId, panel_base_, display_title, title_scale, 16);
        if (title_lbl != kInvalidNodeHandle) {
            bridge_.set_anchor(title_lbl, 0.0f, 0.5f);
            bridge_.set_color(title_lbl, is_header ? kColAccentAction : kColInkPrimary);
            fit_label_width(bridge_, title_lbl, display_title, title_scale, text_max_px, max_text_cols);
            rv.title_lbl = title_lbl;
            row_nodes_.push_back(title_lbl);
        }
        if (rv.has_desc) {
            const std::string display_desc = localize_text(snap.spec.description);
            ArkNodeHandle desc_lbl = bridge_.create_label(
                kOwnerId, panel_base_, display_desc, 0.50f, 16);
            if (desc_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(desc_lbl, 0.0f, 0.5f);
                bridge_.set_color(desc_lbl, kColInkMuted);
                fit_label_width(bridge_, desc_lbl, display_desc, 0.50f, text_max_px, max_text_cols + 10u);
                rv.desc_lbl = desc_lbl;
                row_nodes_.push_back(desc_lbl);
            }
        }

        // 4. Right-aligned interactive controls
        const std::string item_id = snap.spec.id;
        if (is_header) {
            // Non-interactive section divider; no right control.
        } else if (snap.spec.type == SettingControlType::Toggle) {
            const float bw = 136.0f;
            const float bh = 40.0f;
            const float bx = right_edge - bw * 0.5f;
            const bool is_on = (snap.cur_option != 0);
            const std::string opt_text =
                (!snap.spec.options.empty() && snap.cur_option >= 0 &&
                 static_cast<size_t>(snap.cur_option) < snap.spec.options.size())
                    ? snap.spec.options[static_cast<size_t>(snap.cur_option)]
                    : std::to_string(snap.cur_option);

            const char* btn_tex = is_on ? "img/1080/ark_mod_manager/btn_primary.png"
                                        : "img/1080/ark_mod_manager/btn_secondary.png";
            ArkNodeHandle btn = bridge_.create_sprite(kOwnerId, panel_base_, btn_tex, 18);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, bw, bh);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                row_nodes_.push_back(btn);
            }
            const float lbl_scale = 0.58f;
            ArkNodeHandle val_lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(localize_text(opt_text), 10), lbl_scale, 20);
            if (val_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(val_lbl, 0.5f, 0.5f);
                bridge_.set_color(val_lbl, is_on ? kColWhite : kColInkPrimary);
                row_nodes_.push_back(val_lbl);
            }
            rv.controls.push_back(ControlVisual{btn, val_lbl, bx});

            if (touch_) {
                const size_t opt_cnt = std::max<size_t>(1, snap.spec.options.size());
                const int32_t next_opt = static_cast<int32_t>((static_cast<size_t>(snap.cur_option) + 1) % opt_cnt);
                const uint64_t bid = touch_->register_button(
                    kOwnerId,
                    modal_scene_ptr_,
                    btn,
                    base_rect_to_design(bx, ry, bw, bh),
                    true,
                    [this, is_mod_cfg, mod_id, item_id, next_opt]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (is_mod_cfg) {
                            registry_.set_mod_option(mod_id, item_id, next_opt);
                        } else {
                            registry_.set_option(item_id, next_opt);
                        }
                        if (modal_open_) rebuild_rows();
                    },
                    make_press_feedback(&bridge_, btn, val_lbl, sx, sy, lbl_scale));
                if (bid != 0) row_touch_ids_.push_back(bid);
            }
        } else if (snap.spec.type == SettingControlType::Slider) {
            const float step_bw = 48.0f;
            const float bh = 38.0f;
            const float plus_x = right_edge - step_bw * 0.5f;
            const float val_x = plus_x - 66.0f;
            const float minus_x = val_x - 66.0f;
            const float step = (snap.spec.step > 0.0f)
                                   ? snap.spec.step
                                   : (snap.spec.is_integer
                                          ? 1.0f
                                          : std::max(0.01f, (snap.spec.max_value - snap.spec.min_value) * 0.1f));
            const float cur_v = snap.cur_float;

            ArkNodeHandle minus_bg = bridge_.create_sprite(kOwnerId, panel_base_,
                                                           "img/1080/ark_mod_manager/btn_secondary.png", 18);
            float msx = 1.0f, msy = 1.0f;
            if (minus_bg != kInvalidNodeHandle) {
                bridge_.set_anchor(minus_bg, 0.5f, 0.5f);
                bridge_.size_sprite(minus_bg, step_bw, bh);
                if (auto sc = bridge_.get_scale(minus_bg)) {
                    msx = sc->x;
                    msy = sc->y;
                }
                row_nodes_.push_back(minus_bg);
            }
            const float step_lbl_scale = 0.66f;
            ArkNodeHandle minus_lbl = bridge_.create_label(kOwnerId, panel_base_, "-", step_lbl_scale, 20);
            if (minus_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(minus_lbl, 0.5f, 0.5f);
                bridge_.set_color(minus_lbl, kColInkPrimary);
                row_nodes_.push_back(minus_lbl);
            }
            rv.controls.push_back(ControlVisual{minus_bg, minus_lbl, minus_x});

            ArkNodeHandle val_lbl = bridge_.create_label(
                kOwnerId, panel_base_, format_slider_value(cur_v, snap.spec.is_integer), 0.58f, 20);
            if (val_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(val_lbl, 0.5f, 0.5f);
                bridge_.set_color(val_lbl, kColInkPrimary);
                row_nodes_.push_back(val_lbl);
            }
            rv.controls.push_back(ControlVisual{kInvalidNodeHandle, val_lbl, val_x});

            ArkNodeHandle plus_bg = bridge_.create_sprite(kOwnerId, panel_base_,
                                                          "img/1080/ark_mod_manager/btn_secondary.png", 18);
            float psx = 1.0f, psy = 1.0f;
            if (plus_bg != kInvalidNodeHandle) {
                bridge_.set_anchor(plus_bg, 0.5f, 0.5f);
                bridge_.size_sprite(plus_bg, step_bw, bh);
                if (auto sc = bridge_.get_scale(plus_bg)) {
                    psx = sc->x;
                    psy = sc->y;
                }
                row_nodes_.push_back(plus_bg);
            }
            ArkNodeHandle plus_lbl = bridge_.create_label(kOwnerId, panel_base_, "+", step_lbl_scale, 20);
            if (plus_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(plus_lbl, 0.5f, 0.5f);
                bridge_.set_color(plus_lbl, kColInkPrimary);
                row_nodes_.push_back(plus_lbl);
            }
            rv.controls.push_back(ControlVisual{plus_bg, plus_lbl, plus_x});

            if (touch_) {
                const uint64_t mid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, minus_bg, base_rect_to_design(minus_x, ry, step_bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id, cur_v, step]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (is_mod_cfg) {
                            registry_.set_mod_float(mod_id, item_id, cur_v - step);
                        } else {
                            registry_.set_float(item_id, cur_v - step);
                        }
                        if (modal_open_) rebuild_rows();
                    },
                    make_press_feedback(&bridge_, minus_bg, minus_lbl, msx, msy, step_lbl_scale));
                if (mid != 0) row_touch_ids_.push_back(mid);

                const uint64_t pid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, plus_bg, base_rect_to_design(plus_x, ry, step_bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id, cur_v, step]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (is_mod_cfg) {
                            registry_.set_mod_float(mod_id, item_id, cur_v + step);
                        } else {
                            registry_.set_float(item_id, cur_v + step);
                        }
                        if (modal_open_) rebuild_rows();
                    },
                    make_press_feedback(&bridge_, plus_bg, plus_lbl, psx, psy, step_lbl_scale));
                if (pid != 0) row_touch_ids_.push_back(pid);
            }
        } else if (snap.spec.type == SettingControlType::TextDisplay) {
            const float val_x = right_edge - 96.0f;
            ArkNodeHandle val_lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(localize_text(snap.cur_text), 20), 0.56f, 20);
            if (val_lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(val_lbl, 0.5f, 0.5f);
                bridge_.set_color(val_lbl, kColInkMuted);
                row_nodes_.push_back(val_lbl);
            }
            rv.controls.push_back(ControlVisual{kInvalidNodeHandle, val_lbl, val_x});
        } else if (snap.spec.type == SettingControlType::TextInput) {
            const float bw = 168.0f;
            const float bh = 40.0f;
            const float bx = right_edge - bw * 0.5f;
            const std::string display = !snap.cur_text.empty()
                                            ? snap.cur_text
                                            : localize_text(!snap.spec.hint.empty() ? snap.spec.hint : std::string("编辑"));
            ArkNodeHandle btn = bridge_.create_sprite(
                kOwnerId, panel_base_, "img/1080/ark_mod_manager/btn_secondary.png", 18);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, bw, bh);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                row_nodes_.push_back(btn);
            }
            const float lbl_scale = 0.54f;
            ArkNodeHandle lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(display, 14), lbl_scale, 20);
            if (lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(lbl, 0.5f, 0.5f);
                bridge_.set_color(lbl, !snap.cur_text.empty() ? kColInkPrimary : kColInkMuted);
                row_nodes_.push_back(lbl);
            }
            rv.controls.push_back(ControlVisual{btn, lbl, bx});

            if (touch_) {
                const bool has_custom_action = static_cast<bool>(snap.spec.on_action);
                const std::string field_title = localize_text(snap.spec.title);
                const std::string field_hint = localize_text(snap.spec.hint);
                const std::string field_cur = snap.cur_text;
                const uint64_t bid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, btn, base_rect_to_design(bx, ry, bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id, has_custom_action, field_title, field_hint, field_cur]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (has_custom_action) {
                            if (is_mod_cfg) {
                                registry_.trigger_mod_action(mod_id, item_id);
                            } else {
                                registry_.trigger_action(item_id);
                            }
                            return;
                        }
                        if (text_input_handler_) {
                            text_input_handler_(
                                field_title, field_hint, field_cur,
                                [this, is_mod_cfg, mod_id, item_id](bool accepted, const std::string& val) {
                                    if (!accepted) return;
                                    if (is_mod_cfg) {
                                        registry_.set_mod_text(mod_id, item_id, val);
                                    } else {
                                        registry_.set_text(item_id, val);
                                    }
                                    if (modal_open_) rebuild_rows();
                                });
                        }
                    },
                    make_press_feedback(&bridge_, btn, lbl, sx, sy, lbl_scale));
                if (bid != 0) row_touch_ids_.push_back(bid);
            }
        } else if (snap.spec.type == SettingControlType::FilePicker) {
            const float bw = 168.0f;
            const float bh = 40.0f;
            const float bx = right_edge - bw * 0.5f;
            const std::string display = !snap.cur_text.empty()
                                            ? basename_display(snap.cur_text)
                                            : localize_text(!snap.spec.hint.empty() ? snap.spec.hint : std::string("选择文件"));
            ArkNodeHandle btn = bridge_.create_sprite(
                kOwnerId, panel_base_, "img/1080/ark_mod_manager/btn_secondary.png", 18);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, bw, bh);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                row_nodes_.push_back(btn);
            }
            const float lbl_scale = 0.54f;
            ArkNodeHandle lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(display, 14), lbl_scale, 20);
            if (lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(lbl, 0.5f, 0.5f);
                bridge_.set_color(lbl, !snap.cur_text.empty() ? kColInkPrimary : kColInkMuted);
                row_nodes_.push_back(lbl);
            }
            rv.controls.push_back(ControlVisual{btn, lbl, bx});

            if (touch_) {
                const bool has_custom_action = static_cast<bool>(snap.spec.on_action);
                const std::string field_title = localize_text(snap.spec.title);
                const std::string field_hint = localize_text(snap.spec.hint);
                const std::string field_cur = snap.cur_text;
                const std::string mime = snap.spec.file_mime.empty() ? std::string("*/*") : snap.spec.file_mime;
                const uint64_t bid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, btn, base_rect_to_design(bx, ry, bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id, has_custom_action, field_title, field_hint, field_cur, mime]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (has_custom_action) {
                            if (is_mod_cfg) {
                                registry_.trigger_mod_action(mod_id, item_id);
                            } else {
                                registry_.trigger_action(item_id);
                            }
                            return;
                        }
                        auto apply_path = [this, is_mod_cfg, mod_id, item_id](bool ok, const std::string& val) {
                            if (!ok) return;
                            if (is_mod_cfg) {
                                registry_.set_mod_text(mod_id, item_id, val);
                            } else {
                                registry_.set_text(item_id, val);
                            }
                            if (modal_open_) rebuild_rows();
                        };
                        if (file_pick_handler_) {
                            file_pick_handler_(mime, std::move(apply_path));
                        } else if (text_input_handler_) {
                            text_input_handler_(field_title, field_hint, field_cur, std::move(apply_path));
                        }
                    },
                    make_press_feedback(&bridge_, btn, lbl, sx, sy, lbl_scale));
                if (bid != 0) row_touch_ids_.push_back(bid);
            }
        } else if (snap.spec.type == SettingControlType::Submenu) {
            const float bw = 136.0f;
            const float bh = 40.0f;
            const float bx = right_edge - bw * 0.5f;
            const std::string sub_text =
                (!snap.spec.options.empty() && !snap.spec.options.front().empty())
                    ? snap.spec.options.front()
                    : std::string("进入 >");
            ArkNodeHandle btn = bridge_.create_sprite(
                kOwnerId, panel_base_, "img/1080/ark_mod_manager/btn_primary.png", 18);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, bw, bh);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                row_nodes_.push_back(btn);
            }
            const float lbl_scale = 0.58f;
            ArkNodeHandle lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(localize_text(sub_text), 10), lbl_scale, 20);
            if (lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(lbl, 0.5f, 0.5f);
                bridge_.set_color(lbl, kColWhite);
                row_nodes_.push_back(lbl);
            }
            rv.controls.push_back(ControlVisual{btn, lbl, bx});

            if (touch_) {
                const std::string target_sub = snap.spec.target_submenu_id;
                const std::string sub_title = snap.spec.title;
                const uint64_t bid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, btn, base_rect_to_design(bx, ry, bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id, target_sub, sub_title]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (is_mod_cfg) {
                            registry_.trigger_mod_action(mod_id, item_id);
                        } else {
                            registry_.trigger_action(item_id);
                        }
                        if (modal_open_ && !target_sub.empty()) {
                            open_submenu(target_sub, sub_title);
                        }
                    },
                    make_press_feedback(&bridge_, btn, lbl, sx, sy, lbl_scale));
                if (bid != 0) row_touch_ids_.push_back(bid);
            }
        } else {
            // ActionButton
            const float bw = 136.0f;
            const float bh = 40.0f;
            const float bx = right_edge - bw * 0.5f;
            const std::string action_text =
                (!snap.spec.options.empty() && !snap.spec.options.front().empty())
                    ? snap.spec.options.front()
                    : std::string("执行");

            ArkNodeHandle btn = bridge_.create_sprite(kOwnerId, panel_base_,
                                                      "img/1080/ark_mod_manager/btn_primary.png", 18);
            float sx = 1.0f, sy = 1.0f;
            if (btn != kInvalidNodeHandle) {
                bridge_.set_anchor(btn, 0.5f, 0.5f);
                bridge_.size_sprite(btn, bw, bh);
                if (auto sc = bridge_.get_scale(btn)) {
                    sx = sc->x;
                    sy = sc->y;
                }
                row_nodes_.push_back(btn);
            }
            const float lbl_scale = 0.58f;
            ArkNodeHandle lbl = bridge_.create_label(
                kOwnerId, panel_base_, truncate_display(localize_text(action_text), 10), lbl_scale, 20);
            if (lbl != kInvalidNodeHandle) {
                bridge_.set_anchor(lbl, 0.5f, 0.5f);
                bridge_.set_color(lbl, kColWhite);
                row_nodes_.push_back(lbl);
            }
            rv.controls.push_back(ControlVisual{btn, lbl, bx});

            if (touch_) {
                const uint64_t bid = touch_->register_button(
                    kOwnerId, modal_scene_ptr_, btn, base_rect_to_design(bx, ry, bw, bh), true,
                    [this, is_mod_cfg, mod_id, item_id]() {
                        bridge_.play_ui_sfx(bindings::AudioConstants::kDefaultClickSfxId);
                        if (is_mod_cfg) {
                            registry_.trigger_mod_action(mod_id, item_id);
                        } else {
                            registry_.trigger_action(item_id);
                        }
                        if (modal_open_) rebuild_rows();
                    },
                    make_press_feedback(&bridge_, btn, lbl, sx, sy, lbl_scale));
                if (bid != 0) row_touch_ids_.push_back(bid);
            }
        }

        row_visuals_.push_back(std::move(rv));
    }

    layout_rows();
}

void SettingsUiInjector::layout_rows() {
    const float first_row_y = list_top_ - 42.0f;
    size_t visible_count = 0;

    for (size_t i = 0; i < row_visuals_.size(); ++i) {
        const auto& rv = row_visuals_[i];
        const float ry = first_row_y - static_cast<float>(i) * kRowStep + scroll_offset_;
        const bool vis = ((ry + kRowHalfVis) <= (list_top_ + 2.0f)) &&
                         ((ry - kRowHalfVis) >= (list_bot_ - 2.0f));
        if (vis) ++visible_count;

        if (rv.card != kInvalidNodeHandle) {
            bridge_.set_position(rv.card, rv.card_x, ry);
            bridge_.set_visible(rv.card, vis);
        }
        if (rv.accent != kInvalidNodeHandle) {
            bridge_.set_position(rv.accent, rv.accent_x, ry);
            bridge_.set_visible(rv.accent, vis);
        }
        if (rv.title_lbl != kInvalidNodeHandle) {
            bridge_.set_position(rv.title_lbl, rv.title_x, rv.has_desc ? (ry + 14.0f) : ry);
            bridge_.set_visible(rv.title_lbl, vis);
        }
        if (rv.desc_lbl != kInvalidNodeHandle) {
            bridge_.set_position(rv.desc_lbl, rv.desc_x, ry - 14.0f);
            bridge_.set_visible(rv.desc_lbl, vis);
        }
        for (const auto& ctrl : rv.controls) {
            if (ctrl.bg != kInvalidNodeHandle) {
                bridge_.set_position(ctrl.bg, ctrl.x, ry);
                bridge_.set_visible(ctrl.bg, vis);
            }
            if (ctrl.lbl != kInvalidNodeHandle) {
                bridge_.set_position(ctrl.lbl, ctrl.x, ry);
                bridge_.set_visible(ctrl.lbl, vis);
            }
        }
    }
    rendered_rows_ = visible_count;

    // Update right-edge scrollbar track & thumb
    const bool show_scroll = (max_scroll_ > 0.5f);
    if (scrollbar_track_ != kInvalidNodeHandle && bridge_.is_valid(scrollbar_track_)) {
        bridge_.set_visible(scrollbar_track_, show_scroll);
    }
    if (scrollbar_thumb_ != kInvalidNodeHandle && bridge_.is_valid(scrollbar_thumb_)) {
        bridge_.set_visible(scrollbar_thumb_, show_scroll);
        if (show_scroll) {
            const float vp_h = std::max(80.0f, list_top_ - list_bot_);
            const float total_h = vp_h + max_scroll_;
            const float track_h = std::max(24.0f, vp_h - 16.0f);
            const float thumb_h = std::clamp(track_h * (vp_h / total_h), 32.0f, track_h);
            const float ratio = std::clamp(scroll_offset_ / max_scroll_, 0.0f, 1.0f);
            const float top_y = list_top_ - 8.0f - thumb_h * 0.5f;
            const float bot_y = list_bot_ + 8.0f + thumb_h * 0.5f;
            const float thumb_y = top_y - ratio * (top_y - bot_y);
            bridge_.size_sprite(scrollbar_thumb_, 5.0f, thumb_h);
            bridge_.set_position(scrollbar_thumb_, base_w_ - 14.0f, thumb_y);
        }
    }
}

void SettingsUiInjector::clear_tab_nodes() {
    if (touch_) {
        for (uint64_t id : tab_touch_ids_) touch_->unregister_button(id);
    }
    tab_touch_ids_.clear();
    for (ArkNodeHandle h : tab_nodes_) {
        if (bridge_.is_valid(h)) bridge_.remove_node(h);
    }
    tab_nodes_.clear();
    subtitle_lbl_ = kInvalidNodeHandle;
}

void SettingsUiInjector::clear_row_nodes() {
    if (touch_) {
        for (uint64_t id : row_touch_ids_) touch_->unregister_button(id);
    }
    row_touch_ids_.clear();
    for (ArkNodeHandle h : row_nodes_) {
        if (bridge_.is_valid(h)) bridge_.remove_node(h);
    }
    row_nodes_.clear();
    row_visuals_.clear();
    rendered_rows_ = 0;
}

void SettingsUiInjector::clear_modal_nodes() {
    clear_row_nodes();
    clear_tab_nodes();

    if (touch_) {
        for (uint64_t id : modal_touch_ids_) touch_->unregister_button(id);
        if (scroll_area_id_ != 0) {
            touch_->unregister_scroll_area(scroll_area_id_);
            scroll_area_id_ = 0;
        }
    }
    modal_touch_ids_.clear();

    for (ArkNodeHandle h : modal_nodes_) {
        if (bridge_.is_valid(h)) bridge_.remove_node(h);
    }
    modal_nodes_.clear();

    panel_base_ = kInvalidNodeHandle;
    scroll_vp_ = kInvalidNodeHandle;
    scrollbar_track_ = kInvalidNodeHandle;
    scrollbar_thumb_ = kInvalidNodeHandle;
    rendered_rows_ = 0;
}

void SettingsUiInjector::close_modal(bool invoke_on_close) {
    const std::string_view close_reason = invoke_on_close ? "closed" : "closed_silent";
    if (webview_) {
        if (web_modal_handle_ != 0) {
            const uint64_t wh = web_modal_handle_;
            web_modal_handle_ = 0;
            modal_mod_id_.clear();
            modal_target_ = SettingTarget::NativeSettings;
            (void)webview_->close(wh, close_reason);
        }
        // Also dismiss any standalone settings WebView opened via `ark.webview.open_settings(...)`.
        (void)webview_->close_all_for_mod("__ark.settings_web", close_reason);
    } else {
        web_modal_handle_ = 0;
    }

    auto on_close = std::move(modal_on_close_);
    modal_on_close_ = nullptr;
    modal_host_root_ = kInvalidNodeHandle;
    modal_scene_ptr_ = nullptr;
    modal_mod_id_.clear();
    modal_target_ = SettingTarget::NativeSettings;
    submenu_stack_.clear();

    if (!modal_open_) {
        clear_modal_nodes();
        return;
    }
    modal_open_ = false;
    clear_modal_nodes();
    if (touch_) {
        touch_->pop_modal(kModalId);
    }
    if (invoke_on_close && on_close) {
        on_close();
    }
}

} // namespace ark::runtime
