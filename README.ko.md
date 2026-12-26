# R Chromium -- arm64, x86_64

[English](README.md) | [日本語](README.ja.md) | **한국어**

64비트 Haiku -- AArch64(Apple Silicon 및 기타 arm64 기기)와 x86_64 -- 에서
네이티브로 동작하는 Chromium 154입니다. 뒤로/앞으로/새로고침, 주소 입력란,
북마크로 이루어진 BeAPI 툴바가 붙어 있습니다. Noto Sans CJK, Noto Sans Arabic,
Noto Color Emoji를 내장해 한국어, 일본어, 중국어, 아랍어 페이지와 컬러 이모지가
추가 폰트 없이 표시됩니다. arm64에서는 RENKU arm64 이미지(TLSDESC 로더 패치가
적용된 Haiku arm64)에서 동작하며, 순정 Haiku arm64 이미지에서는 로드되지
않습니다. x86_64에서는 순정 Haiku에서 그대로 동작합니다.

두 빌드 모두 이 저장소에서 나옵니다. x86_64 빌드는 예전에
[renkuos-rchromium-x86_64](https://github.com/rainygirl/renkuos-rchromium-x86_64)에
따로 있었습니다. 32비트 x86은
[renkuos-rchromium-x86](https://github.com/rainygirl/renkuos-rchromium-x86)을
보십시오. 포트별 기능 비교는 [docs/PARITY.md](docs/PARITY.md)에 있습니다.

![Haiku arm64 데스크톱에서 news.naver.com을 렌더링하는 R Chromium](docs/images/screenshot-naver.png)

## x86_64에 설치

```sh
pkgman add-repo https://pkgman.rainygirl.com/x86_64
pkgman install rchromium
```

재부팅은 필요 없습니다. pkgman이 기존 저장소 항목을 덮어쓸지 물으면 yes로
답하십시오. 아래의 `sh install.sh`도 같은 일을 하며, 실행한 기기에 맞는 저장소를
고릅니다. 이 아래 설치 설명은 arm64용입니다.

## pkgman으로 설치 (arm64)

R Chromium은 `pkgman.rainygirl.com` 패키지 저장소에 올라가 있습니다. 기기에서
Terminal을 열고 입력합니다:

```sh
pkgman add-repo https://pkgman.rainygirl.com/arm64
pkgman add-repo https://pkgman.rainygirl.com/arm64-system
pkgman install rchromium
```

**renku-arm64 패치 세트로 만든 RENKU 이미지**에는 이 수정이 시스템 패키지에 이미
들어 있으므로(`haiku_rchromium_fixes`를 제공) `arm64-system`은 추가하지 마십시오.
`pkgman install rchromium`만 하면 되고 재부팅도 필요 없습니다. 그 이미지에
`arm64-system`을 추가하면 미디어 스택이 없는 시스템 패키지로 바뀝니다.

다른 arm64 시스템에서는 그다음 **재부팅**합니다. R Chromium은 RenkuOS nightly arm64 이미지에 아직 없는
커널·런타임 로더 수정 두 가지(TLSDESC 로더 패치, `query-valid-pte` 커널 패치)가
필요합니다. `arm64-system` 저장소가 두 수정을 넣은 `haiku` 시스템 패키지를
제공하며, `pkgman install rchromium`이 의존성으로 함께 설치합니다. 다음 부팅부터
적용되고, 그전에는 R Chromium이 `Troubles relocating: Bad data`로 종료되거나
커널이 패닉합니다.

패키지는 약 150 MB이니 `/boot`에 그만큼 여유 공간이 있어야 합니다.
`/boot/system/apps/RChromium/`에 설치되고, **Deskbar -> Applications**에
**R Chromium**이 추가되며 `rchromium` 명령이 생깁니다. 제거는
`pkgman uninstall rchromium`입니다.

`pkgman add-repo`가 `Operation not supported`로 실패하면, 그 이미지는 네트워크
킷에 TLS 지원 없이 빌드된 것입니다(RenkuOS nightly minimum 이미지가 그렇습니다).
이 이미지는 1970-01-01로 부팅하므로 먼저 시계를 맞추고 HTTP 주소를 사용합니다:

```sh
date -u 091612002026        # MMDDhhmmYYYY, 현재 UTC 시각
yes | pkgman add-repo http://pkgman.rainygirl.com/arm64
yes | pkgman add-repo http://pkgman.rainygirl.com/arm64-system
pkgman install rchromium
```

설치 후 재부팅합니다. 이 이미지는 부팅할 때마다 시계가 다시 1970으로 돌아가므로,
R Chromium을 실행하기 전에 시계를 맞추세요. 안 맞추면 모든 HTTPS 사이트가
`ERR_CERT_DATE_INVALID`로 실패합니다.

`yes |`는 HTTPS 시도가 실패하며 남긴 저장소 설정 때문에 pkgman이 묻는
"overwrite?"에 답하기 위한 것입니다.

## 설치 스크립트로 설치

`install.sh`는 위 명령과 같은 일을 합니다 -- 시계가 틀리면 맞추고, 저장소 두 개를
등록하며(이미지에 TLS가 없으면 HTTP로 전환), `rchromium`을 설치하고, 시스템
패키지가 교체됐으면 재부팅하라고 알립니다. `sh`, `openssl`, `pkgman`만 있으면
되므로 minimum 이미지에서도 동작합니다. 체크아웃에서:

```sh
sh install.sh
```

체크아웃 없이 쓰려면 openssl로 받습니다(minimum 이미지에는 curl, wget, python3가
없습니다):

```sh
printf 'GET /rainygirl/renkuos-rchromium-arm64/main/install.sh HTTP/1.0\r\nHost: raw.githubusercontent.com\r\n\r\n' | openssl s_client -quiet -connect raw.githubusercontent.com:443 -servername raw.githubusercontent.com 2>/dev/null > /tmp/i.raw
{ while IFS= read -r l; do [ "$l" = $'\r' ] && break; done; cat; } < /tmp/i.raw > /tmp/install.sh
sh /tmp/install.sh
```

예전 tarball 방식은 `sh install.sh --tarball`로 남아 있습니다(python3가 필요한
`install.py`에 위임). 릴리스를 `~/config/non-packaged/apps/RChromium/`에 풀지만
커널·로더 수정은 넣지 않습니다.

## 실행

데스크톱의 **R Chromium**을 더블클릭하거나 **Deskbar -> Applications**에서
고릅니다. Terminal에서는:

```sh
rchromium https://news.naver.com
```

- **뒤로 / 앞으로 / 새로고침** -- 왼쪽의 아이콘 버튼. 페이지 로딩 중에는
  새로고침이 중지 버튼으로 바뀝니다.
- **주소 입력란** -- URL을 입력하고 Enter. `example.com`처럼 입력하면
  `https://example.com`을 엽니다.
- **별** -- 현재 페이지를 날짜 그룹("Today", ...) 아래에 북마크합니다.
  북마크된 페이지에서는 별이 눌린 상태(금색)로 보이고, 다시 누르면 북마크가
  해제됩니다.
- **메뉴** -- 검색 가능한 북마크 창을 엽니다. 항목을 더블클릭하면 열립니다.
  **Default browser...**도 여기 있습니다(아래).
- **다운로드** -- 파일은 `~/Downloads`에 저장됩니다(같은 이름이 있으면
  ` (1)`이 붙습니다). Downloads 창에 진행률, 속도, 남은 시간이 표시되고
  Cancel, Show in folder, Clear finished 버튼이 있습니다. 다운로드가 끝나면
  Tracker에서 그 폴더가 열립니다.

### 기본 브라우저

R Chromium은 스스로 기본 브라우저가 되지 않습니다. 다른 앱(메일, Terminal의
`open https://...`, R oca, 문서 안의 링크)에서 여는 링크와 HTML 파일을
R Chromium에서 열려면 **메뉴 -> Default browser...**에서 **Make default**를
고르거나 `rchromium --default-browser on`을 실행합니다. 다시 열어
**Stop using R Chromium**을 고르면(또는 `rchromium --default-browser off`)
원래 열던 앱에게, 기록이 없으면 WebPositive에게 돌려줍니다.
`rchromium --default-browser status`는 `on`이나 `off`를 출력합니다.

`application/x-vnd.Be.URL.http`, `application/x-vnd.Be.URL.https`,
`text/html`의 기본 앱(preferred application)을 R Chromium으로 바꾸고
(FileTypes에서 바꾸는 것과 같습니다): 링크는 런처
(`application/x-vnd.rainygirl-RChromium`)가, HTML 파일은 그 옆의 **Open in R
Chromium**(`application/x-vnd.rainygirl-RChromium-open`)이 받습니다. Open in R
Chromium은 Tracker와 `open`이 보내는 파일을 런처에 넘겨 주는 작은 앱입니다.
원래 앱은 `~/config/settings/rchromium/default-browser`에
기록해 둡니다. R Chromium이 이미 실행 중이면 링크는 그 R Chromium의 새 창에서
열리고, 아니면 R Chromium이 그 링크로 시작합니다.

### 업데이트 알림

R Chromium을 실행하면 런처가 백그라운드에서, 하루에 한 번까지만, 패키지
저장소에 이 아키텍처용 더 새로운 `rchromium`이 있는지 확인합니다. 있으면
알림으로 알려 줍니다. R AppMarket에서, 또는 `pkgman update rchromium`으로
업데이트하면 됩니다. 시작은 확인을 기다리지 않고, 네트워크가 없으면 아무
표시도 하지 않습니다. `curl`, `wget`, `python3` 중 하나와 패키지로 한 설치가
필요합니다(tarball 설치에는 비교할 패키지 버전이 없습니다). 끄려면
`~/config/settings/rchromium/launcher.conf`에 `update_check=off`를 넣거나
`RCH_UPDATE_CHECK=0`을 설정하세요. 마지막 확인 시각은
`~/config/settings/rchromium/last-update-check`에 남습니다.

### 메모리 부족 경고

R Chromium이 실행되는 동안 런처가 20초마다 남은 메모리를 확인합니다
(`sysinfo -mem`). 256 MB보다 적게 남으면 알림을 띄워, 시스템 메모리가 바닥나기
전에 창을 닫을 수 있게 합니다. 한 번 경고한 뒤에는 남은 메모리가 기준의 1.5배
위로 회복되어야 다시 경고합니다. 감시는 브라우저와 함께 끝나고 1 MB도 쓰지
않습니다.

끄려면 `~/config/settings/rchromium/launcher.conf`에 `memory_warning=off`를,
기준을 바꾸려면 `memory_warning_mb=400`처럼 MB 단위로 쓰세요. 한 번만 바꿀
때는 `RCH_MEMORY_WARNING=0`, `RCH_MEMORY_WARNING_MB=<MB>`를 설정합니다.

### 메모리가 부족할 때

여유 메모리가 줄어들면 R Chromium은 Chrome처럼 스스로 메모리를 비웁니다.

- 여유 메모리가 RAM의 25 % 아래로 내려가면 페이지들이 다시 만들 수 있는
  것들(캐시된 이미지와 글꼴, JavaScript 가비지, 뒤로 가기 캐시)을 버립니다.
- 12 % 아래로 내려가면 가장 오래 뒤에 있던 창의 페이지도 내려놓습니다(그 창이
  5분 이상 쓰이지 않았을 때). 페이지를 닫아 메모리를 비우고 창은 남겨 두며,
  창 제목에 "(unloaded to free memory)"가 붙고 어떤 페이지인지 알림이 뜹니다.
  그 창으로 돌아가면 페이지를 다시 불러옵니다(Chrome처럼 입력하던 내용과 스크롤
  위치는 사라집니다). 지금 쓰는 창, 소리를 내는 페이지, 아직 불러오는 페이지는
  내려놓지 않으며, 30초에 창 하나까지만 내려놓습니다.

```
memory_pressure=30,15    # launcher.conf: RAM 대비 여유 비율 % (기본 25,12)
memory_pressure=off      # 메모리 압박 처리를 하지 않음
discard_after_min=10     # 10분 이상 안 쓴 창만 내려놓음 (기본 5)
discard_after_min=off    # 캐시는 비우되 창은 내려놓지 않음
```

한 번만 바꿀 때는 `RCH_MEMORY_PRESSURE`, `RCH_DISCARD_AFTER_MIN`을 씁니다.
설치한 웹 앱은 기본값을 씁니다.

### 디스크 사용량

페이지 캐시와 스크립트 캐시는 각각 디스크에 맞는 한도로 유지됩니다. 프로필이
있는 볼륨의 여유 공간이 4 GB보다 적으면 64 MB, 아니면 256 MB입니다(Chromium에
맡겨 두면 페이지 캐시만 320 MB까지 씁니다). 캐시가 한도의 두 배를 넘게
자라 있으면(예: 이전 버전에서) 런처가 브라우저를 시작하기 전에 비웁니다.

```
disk_cache_mb=128        # launcher.conf: MB 단위 고정 한도
disk_cache_mb=auto       # 여유 공간에 따라 64 또는 256 MB (기본값)
disk_cache_mb=off        # Chromium 자체 크기, 비우지 않음
```

한 번만 바꿀 때는 `RCH_DISK_CACHE_MB=<MB>`를 설정합니다.

지금 바로 공간을 비우려면 R Chromium 창(설치한 웹 앱 포함)을 모두 닫고
다음을 실행합니다.

```sh
rchromium --clean-profile
```

프로필(`~/config/settings/content_shell`, 또는 뒤에 적은 디렉터리)의 캐시 --
페이지·스크립트·GPU 캐시, 서비스 워커 캐시, 남은 blob 파일 -- 를 지우고 얼마나
비웠는지 알려 줍니다. 쿠키, 방문 기록, 북마크, 사이트 데이터, 확장 기능, 설정은
건드리지 않습니다. R Chromium이 실행 중이면 아무것도 지우지 않습니다.

## 제거

```sh
pkgman uninstall rchromium
```

또는 `sh install.sh --uninstall`. 패치된 `haiku` 시스템 패키지는 그대로
남습니다. 원래 패키지의 상위 호환입니다.

## 확장 기능

Chrome 확장(Manifest V3)은 프로필의 `Extensions` 폴더
(`~/config/settings/content_shell/Extensions`)에서 불러옵니다. 압축을 푼 확장
하나가 폴더 하나입니다. `--load-extension=<dir>`로 한 번만 불러올 수도 있습니다.
action이 있는 확장은 툴바에 버튼이 생기고, 배지와 팝업도 나옵니다. Brave Shields의
광고 차단을 테스트했고, 되는 것과 빠진 것은 [docs/EXTENSIONS.md](docs/EXTENSIONS.md)에
있습니다.

페이지는 각자의 프로세스에서 렌더링되고, 이 프로세스는 웹 콘텐츠를 다루기 전에 root
권한을 버립니다([docs/SANDBOX.md](docs/SANDBOX.md)). 그래서 공격당한 페이지가 사용자
파일을 쓸 수는 없지만, 완전한 샌드박스는 아닙니다.

## 기여자

소스에서 빌드하는 방법은 [BUILDING.ko.md](BUILDING.ko.md)를 참고하십시오.

- [idumych](https://github.com/idumych) -- 확장 기능, 렌더러 샌드박스, 멀티프로세스,
  아랍어·컬러 이모지 폰트, x86_64 Linux 호스트 빌드

## AI 활용 고지

이 프로그램은 Claude와 함께 작업해 만들었습니다.
