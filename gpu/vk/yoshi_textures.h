// Made by scripts/wonder_yoshi_textures.py from the supported game: XXH64 of each Yoshi texture's top level as
// the game holds it, its size, whose colour it is and its kind (yoshi_colour.h). Hashes only, no game data.
#pragma once
#include "yoshi_colour.h"

namespace yoshi_colour {

struct Texel { uint64_t hash; uint16_t width, height; uint8_t variant; Kind kind; };
inline constexpr Texel kTextures[] = {   // (sorted by hash)
    {0x021355a2e8d4221cull, 512, 512, 3, Skin},   // JumpUniSuperBodyMat_Alb.10
    {0x02346005d4be38f7ull, 256, 256, 3, Standee},   // KakashiYoshiBlue05
    {0x03cfbf8057324bb5ull, 128, 128, 1, Face},   // YoshiFaceMat_Alb.1
    {0x04e2fa0e90171e52ull, 512, 512, 3, Face},   // YoshiFaceMat_Alb.7
    {0x06355e1d0ed871a1ull, 256, 256, 2, Standee},   // KakashiYoshiYellow01
    {0x06bbb2f6ee81c47dull, 256, 256, 0, Board},   // YoshiGreen09_BoardMat_Alb
    {0x08f39db331fc8cb9ull, 256, 256, 0, Board},   // YoshiGreen08_BoardMat_Alb
    {0x0cb947e3cba366adull, 256, 256, 1, Standee},   // KakashiYoshiRed06
    {0x0fa89d66d768205dull, 512, 512, 0, Skin},   // YoshiParachuteMat_Alb.0
    {0x1050cf8b3ad6754full, 256, 256, 1, Standee},   // KakashiYoshiRed02
    {0x131e7d5e9566aa47ull, 128, 128, 0, Skin},   // YoshiBodyMat_Alb.0
    {0x139b678cb9bc0f72ull, 256, 256, 2, Standee},   // KakashiYoshiYellow03
    {0x14d409f867ed47edull, 256, 256, 1, Board},   // YoshiRed00_BoardMat_Alb
    {0x158c5ebd1466019bull, 300, 300, 1, Icon},   // CharaImgBridgeYoshiRed
    {0x18aa55cae3708e49ull, 320, 320, 1, Icon},   // IconPlayerBridgeYoshiRed
    {0x18cc63204ef8acf1ull, 512, 512, 1, Skin},   // YoshiBallEyelidMat_Alb.01
    {0x18d47c58e7220435ull, 512, 512, 3, Skin},   // JumpUniBodyMat_Alb.10
    {0x19e08265bd6419f3ull, 256, 256, 0, Face},   // YoshiBallFaceMat_Alb.00
    {0x1aeb9d89300bebe3ull, 512, 512, 2, Face},   // YoshiFaceMat_Alb.2
    {0x1c5423285b39592full, 256, 256, 2, Standee},   // KakashiYoshiYellow00
    {0x1d4a44da6507d01eull, 512, 512, 1, Skin},   // JumpUniSuperBodyMat_Alb.8
    {0x20801cfab3de24b9ull, 512, 512, 3, Skin},   // YoshiKuriboEggMat_Alb.3
    {0x20946e726215c997ull, 320, 320, 0, Icon},   // IconPlayerYoshiGreen
    {0x222261b4ec79e1fdull, 256, 256, 3, Standee},   // KakashiYoshiBlue09
    {0x22b2096282581faeull, 512, 512, 1, Skin},   // YoshiBodyMat_Alb.1
    {0x22ffa5756c61c9d6ull, 256, 256, 0, Standee},   // KakashiYoshiGreen03
    {0x241b91a8bdf4967eull, 256, 256, 2, Standee},   // KakashiYoshiYellow09
    {0x25d8e0b1a5177b17ull, 400, 400, 2, Icon},   // IconDummyKakashiYoshiYellow00
    {0x25eb39ccb17aeeb7ull, 256, 256, 3, Standee},   // KakashiYoshiBlue03
    {0x267f0bd247743431ull, 256, 256, 0, Board},   // YoshiGreen05_BoardMat_Alb
    {0x2ae208509d04e8b1ull, 256, 256, 2, Face},   // YoshiBallFaceMat_Alb.02
    {0x2b23dbd0225f5a59ull, 512, 512, 1, Skin},   // YoshiBallBodyMat_Alb.01
    {0x2b67538953b21cc2ull, 512, 512, 0, Face},   // YoshiBalloonFaceMat_Alb.0
    {0x2bf6c18dee7fd66eull, 256, 256, 1, Board},   // YoshiRed02_BoardMat_Alb
    {0x2d04598909112467ull, 512, 512, 2, Skin},   // JumpUniBodyMat_Alb.9
    {0x30ab754b902330edull, 256, 256, 3, Standee},   // KakashiYoshiBlue02
    {0x336fbddcf8edfd81ull, 320, 320, 2, Icon},   // IconPlayerYoshiYellow
    {0x337a8b7c44c9a071ull, 128, 128, 1, Skin},   // YoshiBodyMat_Alb.1
    {0x362bfbf7c519d879ull, 300, 300, 2, Portrait},   // CharaImgYoshiYellow
    {0x385dc7ec6831a3b1ull, 512, 512, 2, Skin},   // YoshiKuriboEggMat_Alb.2
    {0x38e242b0aa9e5645ull, 256, 256, 3, Board},   // YoshiBlue07_BoardMat_Alb
    {0x3a16bb53ede1651bull, 400, 400, 1, Icon},   // IconDummyKakashiYoshiRed00
    {0x3a16e989db834205ull, 256, 256, 2, Board},   // YoshiYellow07_BoardMat_Alb
    {0x3c15cdde3018805eull, 256, 256, 3, Board},   // YoshiBlue00_BoardMat_Alb
    {0x3d233082fc8e972cull, 512, 512, 2, Skin},   // YoshiParachuteMat_Alb.2
    {0x3e04c8270318b1a6ull, 256, 256, 0, Board},   // YoshiGreen00_BoardMat_Alb
    {0x401db9fdff67feedull, 512, 512, 1, Face},   // YoshiBalloonFaceMat_Alb.1
    {0x412007748574021bull, 300, 300, 2, Icon},   // CharaImgBridgeYoshiYellow
    {0x41ae06699d9b779dull, 256, 256, 0, Board},   // YoshiGreen04_BoardMat_Alb
    {0x430e6d2175a7dd01ull, 256, 256, 1, Face},   // YoshiBallFaceMat_Alb.01
    {0x4469701516728c5full, 256, 256, 2, Board},   // YoshiYellow00_BoardMat_Alb
    {0x47b8ac65f9dc6dc3ull, 512, 512, 2, Skin},   // YoshiBodyMat_Alb.2
    {0x482c5ffb71acecaeull, 256, 256, 3, Standee},   // KakashiYoshiBlue01
    {0x4977c853b125540eull, 256, 256, 3, Standee},   // KakashiYoshiBlue07
    {0x4a3ecfafb7f7c96cull, 512, 512, 3, Face},   // YoshiFaceMat_Alb.3
    {0x4a56147ab9523728ull, 256, 256, 0, Standee},   // KakashiYoshiGreen08
    {0x4cf2029e7badcef1ull, 256, 256, 2, Board},   // YoshiYellow04_BoardMat_Alb
    {0x50f880dcfbf80c9aull, 256, 256, 3, Standee},   // KakashiYoshiBlue08
    {0x53132f4ee673c5c5ull, 300, 300, 1, Portrait},   // CharaImgYoshiRed
    {0x547afc8921adfabbull, 512, 512, 2, Skin},   // JumpUniSuperBodyMat_Alb.9
    {0x5573ad83d0149068ull, 320, 320, 1, Icon},   // IconPlayerYoshiRed
    {0x569d570008c13c31ull, 256, 256, 0, Plain},   // KakashiYoshiGreen11
    {0x58ec782f38f8107dull, 256, 256, 2, Board},   // YoshiYellow11_BoardMat_Alb
    {0x59a5b35107466d5aull, 256, 256, 2, Standee},   // KakashiYoshiYellow04
    {0x5a577fc240dd5187ull, 512, 512, 3, Face},   // YoshiBalloonFaceMat_Alb.3
    {0x5ae4458c77d3d054ull, 256, 256, 2, Standee},   // KakashiYoshiYellow07
    {0x5db80414a54e2edeull, 512, 512, 2, Emblem},   // FlagMiddleSymbolMat_Alb.10
    {0x5e57f94a37fa6de7ull, 256, 256, 2, Emblem},   // BlockCharaBMat_Alb.11
    {0x61a91d9d55b27fc9ull, 256, 256, 0, Standee},   // KakashiYoshiGreen00
    {0x61b1c7dbcc782834ull, 512, 512, 3, Skin},   // YoshiBallEyelidMat_Alb.03
    {0x629c3dbd4ca0f832ull, 256, 256, 1, Emblem},   // BlockCharaBMat_Alb.9
    {0x62e9b9c891920deaull, 256, 256, 3, Face},   // YoshiBallFaceMat_Alb.03
    {0x65c9f58fa24ae6cbull, 256, 256, 0, Standee},   // KakashiYoshiGreen06
    {0x6645b1c3396f7960ull, 512, 512, 1, Emblem},   // GoalFlagMat_Alb.10
    {0x676b520bc14a20cdull, 512, 512, 2, Skin},   // YoshiBallEyelidMat_Alb.02
    {0x6852ee9e0591cf0aull, 256, 256, 2, Board},   // YoshiYellow10_BoardMat_Alb
    {0x6cccea973d6819f8ull, 256, 256, 1, Board},   // YoshiRed05_BoardMat_Alb
    {0x6cd7453d28ece179ull, 256, 256, 2, Board},   // YoshiYellow02_BoardMat_Alb
    {0x6d9c4ba4627bb04aull, 512, 512, 3, Skin},   // YoshiBalloonBodyMat_Alb.3
    {0x6e717b7ac9e91349ull, 256, 256, 2, Board},   // YoshiYellow09_BoardMat_Alb
    {0x6e7a177e4639a513ull, 256, 256, 2, Plain},   // KakashiYoshiYellow10
    {0x6f6961b6cb270295ull, 256, 256, 0, Board},   // YoshiGreen06_BoardMat_Alb
    {0x6faabf18870a60e9ull, 256, 256, 1, Board},   // YoshiRed10_BoardMat_Alb
    {0x705253b5ded700b3ull, 256, 256, 1, Board},   // YoshiRed08_BoardMat_Alb
    {0x74b7bcffa4fd9c55ull, 512, 512, 1, Face},   // YoshiFaceMat_Alb.5
    {0x76392a2a02d44588ull, 256, 256, 2, Plain},   // KakashiYoshiYellow11
    {0x771a63df187747e9ull, 256, 256, 3, Standee},   // KakashiYoshiBlue04
    {0x78fdf7d94c65d680ull, 256, 256, 0, Standee},   // KakashiYoshiGreen04
    {0x7a569947b54c4f0aull, 512, 512, 2, Skin},   // YoshiBalloonBodyMat_Alb.2
    {0x7a9926ae26807091ull, 256, 256, 1, Board},   // YoshiRed04_BoardMat_Alb
    {0x7b4556b939a060f1ull, 300, 300, 3, Portrait},   // CharaImgYoshiBlue
    {0x7d26d289829ad96dull, 512, 512, 0, Skin},   // JumpUniSuperBodyMat_Alb.7
    {0x7d81e62a6d3a2758ull, 256, 256, 3, Plain},   // KakashiYoshiBlue10
    {0x7e19b1a76d421ddbull, 128, 128, 3, Skin},   // YoshiBodyMat_Alb.3
    {0x7e61a7d75b772f58ull, 400, 400, 0, Glow},   // IconDummyKakashiYoshiGreen01
    {0x7f480514db3b4c6full, 256, 256, 1, Standee},   // KakashiYoshiRed05
    {0x8015721f46a6cc47ull, 512, 512, 1, Skin},   // YoshiKuriboEggMat_Alb.1
    {0x820b978924d4fd42ull, 256, 256, 1, Board},   // YoshiRed06_BoardMat_Alb
    {0x836aebf301e7c3dbull, 256, 256, 3, Board},   // YoshiBlue10_BoardMat_Alb
    {0x83ab4fa3f5322e38ull, 256, 256, 1, Board},   // YoshiRed01_BoardMat_Alb
    {0x84e679bb30e2fa54ull, 128, 128, 3, Face},   // YoshiFaceMat_Alb.3
    {0x864f79e8ff2f3ff7ull, 256, 256, 3, Board},   // YoshiBlue08_BoardMat_Alb
    {0x86ade1f94ec9a503ull, 256, 256, 1, Board},   // YoshiRed07_BoardMat_Alb
    {0x86f88998626570e3ull, 512, 512, 0, Skin},   // YoshiBodyMat_Alb.0
    {0x8729a04078a1e245ull, 512, 512, 0, Skin},   // YoshiBallEyelidMat_Alb.00
    {0x88618e900bff7b77ull, 400, 400, 1, Glow},   // IconDummyKakashiYoshiRed01
    {0x886295afa23cafacull, 512, 512, 3, Emblem},   // GoalFlagMat_Alb.12
    {0x89386e94ff41d814ull, 256, 256, 1, Board},   // YoshiRed11_BoardMat_Alb
    {0x8aada3ba600138d9ull, 128, 128, 0, Face},   // YoshiFaceMat_Alb.0
    {0x8ab99f7fac5c0454ull, 256, 256, 0, Board},   // YoshiGreen01_BoardMat_Alb
    {0x8bd08f6669b0b359ull, 256, 256, 2, Board},   // YoshiYellow03_BoardMat_Alb
    {0x8e563d51b629a577ull, 256, 256, 2, Board},   // YoshiYellow01_BoardMat_Alb
    {0x946ad2ac6ffd7be7ull, 256, 256, 2, Standee},   // KakashiYoshiYellow06
    {0x963af612ab87caafull, 512, 512, 0, Face},   // YoshiFaceMat_Alb.4
    {0x99201f19d7211d74ull, 512, 512, 1, Emblem},   // FlagMiddleSymbolMat_Alb.9
    {0x9c30da8f44129ca8ull, 256, 256, 3, Board},   // YoshiBlue09_BoardMat_Alb
    {0x9dcd68fd901b3116ull, 512, 512, 0, Skin},   // YoshiBallBodyMat_Alb.00
    {0x9e082ea0128f7408ull, 512, 512, 2, Emblem},   // GoalFlagMat_Alb.11
    {0x9f3c794e49f3920full, 256, 256, 0, Board},   // YoshiGreen03_BoardMat_Alb
    {0xa03dfa6c07370238ull, 320, 320, 3, Icon},   // IconPlayerYoshiBlue
    {0xa472ebcb45ff35abull, 256, 256, 2, Standee},   // KakashiYoshiYellow05
    {0xa5cbdfa729621245ull, 256, 256, 1, Plain},   // KakashiYoshiRed11
    {0xa73c641c9df648ebull, 256, 256, 1, Board},   // YoshiRed03_BoardMat_Alb
    {0xa88c0443347cf043ull, 128, 128, 2, Face},   // YoshiFaceMat_Alb.2
    {0xa90f38160ce0bb9aull, 256, 256, 1, Standee},   // KakashiYoshiRed01
    {0xabb7e5bfd75a5cbbull, 256, 256, 0, Standee},   // KakashiYoshiGreen02
    {0xabddd263be47ff82ull, 256, 256, 2, Standee},   // KakashiYoshiYellow08
    {0xacf5371540c5d267ull, 256, 256, 1, Board},   // YoshiRed09_BoardMat_Alb
    {0xae2ab4f4d952f74cull, 256, 256, 3, Board},   // YoshiBlue02_BoardMat_Alb
    {0xae4ff3998b39af61ull, 256, 256, 0, Board},   // YoshiGreen10_BoardMat_Alb
    {0xae63c9747146f851ull, 256, 256, 3, Emblem},   // BlockCharaBMat_Alb.10
    {0xae7daf85f6163479ull, 512, 512, 0, Face},   // YoshiFaceMat_Alb.0
    {0xb003db1c2740e948ull, 300, 300, 0, Icon},   // CharaImgBridgeYoshiGreen
    {0xb0ba48345ac51e36ull, 512, 512, 0, Emblem},   // GoalFlagMat_Alb.9
    {0xb0e0080d587d3e9cull, 256, 256, 3, Board},   // YoshiBlue11_BoardMat_Alb
    {0xb222e9dab6142dafull, 256, 256, 3, Standee},   // KakashiYoshiBlue00
    {0xb45affc5f3d8a3cfull, 256, 256, 3, Plain},   // KakashiYoshiBlue11
    {0xb4a5616f10ffa46dull, 512, 512, 2, Face},   // YoshiFaceMat_Alb.6
    {0xb4a95d44a2466cbeull, 400, 400, 3, Glow},   // IconDummyKakashiYoshiBlue01
    {0xb589f2d6bd040adaull, 400, 400, 2, Glow},   // IconDummyKakashiYoshiYellow01
    {0xb63093cdf45747ecull, 300, 300, 3, Icon},   // CharaImgBridgeYoshiBlue
    {0xb708eb2993f0995dull, 512, 512, 3, Skin},   // YoshiParachuteMat_Alb.3
    {0xb9477956b86c694aull, 256, 256, 0, Emblem},   // BlockCharaBMat_Alb.8
    {0xb9741ccb20d906c5ull, 256, 256, 3, Standee},   // KakashiYoshiBlue06
    {0xbad1d7d097a1bea7ull, 256, 256, 2, Standee},   // KakashiYoshiYellow02
    {0xbcb4d70db31a1089ull, 300, 300, 0, Portrait},   // CharaImgYoshiGreen
    {0xbd4199b8ca152395ull, 512, 512, 3, Skin},   // YoshiBallBodyMat_Alb.03
    {0xc39ecfdfbb4915dcull, 400, 400, 0, Icon},   // IconDummyKakashiYoshiGreen00
    {0xc5132c1808e9327full, 256, 256, 1, Standee},   // KakashiYoshiRed08
    {0xc59f5abbda603919ull, 256, 256, 0, Board},   // YoshiGreen07_BoardMat_Alb
    {0xc6bf16e626d2a7e1ull, 512, 512, 1, Skin},   // YoshiParachuteMat_Alb.1
    {0xc6dc352094f29cb9ull, 256, 256, 2, Board},   // YoshiYellow06_BoardMat_Alb
    {0xc8c8d50b35b82a5aull, 512, 512, 0, Skin},   // JumpUniBodyMat_Alb.7
    {0xcb3a0c409bfb4c37ull, 256, 256, 0, Board},   // YoshiGreen11_BoardMat_Alb
    {0xcb4e82884251c1d6ull, 256, 256, 1, Standee},   // KakashiYoshiRed07
    {0xcf2f3dd0f696b5e8ull, 512, 512, 3, Emblem},   // FlagMiddleSymbolMat_Alb.11
    {0xd2ba96db560fe7e8ull, 256, 256, 0, Standee},   // KakashiYoshiGreen09
    {0xd7e0e4916ec6f5e3ull, 256, 256, 3, Board},   // YoshiBlue05_BoardMat_Alb
    {0xd81af7bb787a5900ull, 512, 512, 0, Emblem},   // FlagMiddleSymbolMat_Alb.8
    {0xd82c1f2f776e8532ull, 320, 320, 2, Icon},   // IconPlayerBridgeYoshiYellow
    {0xdb9801546286c005ull, 256, 256, 1, Standee},   // KakashiYoshiRed04
    {0xdc337175b37bc8ceull, 256, 256, 2, Board},   // YoshiYellow05_BoardMat_Alb
    {0xdc93a2616f781403ull, 320, 320, 0, Icon},   // IconPlayerBridgeYoshiGreen
    {0xde23c716bc51296dull, 400, 400, 3, Icon},   // IconDummyKakashiYoshiBlue00
    {0xdf1f29d020398dc0ull, 512, 512, 1, Skin},   // YoshiBalloonBodyMat_Alb.1
    {0xdfa3420b8cc18b09ull, 512, 512, 0, Skin},   // YoshiBalloonBodyMat_Alb.0
    {0xdfa533114635e309ull, 128, 128, 2, Skin},   // YoshiBodyMat_Alb.2
    {0xdfb6e3f8d268b177ull, 256, 256, 1, Standee},   // KakashiYoshiRed09
    {0xe2df4beacc1996dfull, 256, 256, 3, Board},   // YoshiBlue06_BoardMat_Alb
    {0xe426aea2c0d1a81cull, 256, 256, 0, Plain},   // KakashiYoshiGreen10
    {0xe5122d717a8afd58ull, 512, 512, 1, Face},   // YoshiFaceMat_Alb.1
    {0xeb79e7b5724b0408ull, 256, 256, 3, Board},   // YoshiBlue03_BoardMat_Alb
    {0xed8917f79252268bull, 256, 256, 1, Standee},   // KakashiYoshiRed00
    {0xef4c1601b7b42b62ull, 512, 512, 2, Face},   // YoshiBalloonFaceMat_Alb.2
    {0xf2de75def9467951ull, 256, 256, 3, Board},   // YoshiBlue01_BoardMat_Alb
    {0xf31a5ec5df1c631aull, 320, 320, 3, Icon},   // IconPlayerBridgeYoshiBlue
    {0xf41c9a52717014b4ull, 256, 256, 0, Standee},   // KakashiYoshiGreen07
    {0xf44a80aecb6c191cull, 256, 256, 3, Board},   // YoshiBlue04_BoardMat_Alb
    {0xf44d4ecd96457c1bull, 256, 256, 1, Plain},   // KakashiYoshiRed10
    {0xf52eb12df06f0b72ull, 256, 256, 0, Standee},   // KakashiYoshiGreen05
    {0xf6b566d8ba6a385eull, 256, 256, 2, Board},   // YoshiYellow08_BoardMat_Alb
    {0xf8104403b0ed11a9ull, 512, 512, 2, Skin},   // YoshiBallBodyMat_Alb.02
    {0xf97f57181f56101full, 256, 256, 1, Standee},   // KakashiYoshiRed03
    {0xf985731fea769f4full, 512, 512, 1, Skin},   // JumpUniBodyMat_Alb.8
    {0xf9ed69d7b755cad9ull, 512, 512, 3, Skin},   // YoshiBodyMat_Alb.3
    {0xfa9196158ac3b684ull, 512, 512, 0, Skin},   // YoshiKuriboEggMat_Alb.0
    {0xff07f7c7cf2251ccull, 256, 256, 0, Standee},   // KakashiYoshiGreen01
    {0xffe719c311ae1b90ull, 256, 256, 0, Board},   // YoshiGreen02_BoardMat_Alb
};

/// Any Yoshi texture this size? (before a texture's bytes are hashed)
inline bool size_known(uint32_t w, uint32_t h) {
    return (w == 128 && h == 128) || (w == 256 && h == 256) || (w == 300 && h == 300) || (w == 320 && h == 320) || (w == 400 && h == 400) || (w == 512 && h == 512);
}
/// Its place in kTextures, -1 none
inline int find(uint64_t hash, uint32_t w, uint32_t h) {
    const Texel* end = kTextures + sizeof kTextures / sizeof kTextures[0];
    const Texel* t = std::lower_bound(kTextures, end, hash, [](const Texel& a, uint64_t v) { return a.hash < v; });
    return t != end && t->hash == hash && t->width == w && t->height == h ? (int)(t - kTextures) : -1;
}

} // namespace yoshi_colour
