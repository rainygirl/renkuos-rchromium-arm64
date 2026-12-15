# R Chromium 빌드하기 (arm64, x86_64)

[English](BUILDING.md) | **한국어**

이 저장소는 하나의 Chromium 트리에서 64비트 Haiku용(AArch64와 x86_64)
Chromium **154.0.8036.0**을 빌드합니다. Chromium 체크아웃은 수십 GB라서 이
저장소에 포함하지 않습니다. 받아 둔 `chromium/src` 위에 `port/`를 적용하는
방식입니다.

크로스 컴파일로 진행하는 긴 빌드이고, 일부 단계는 수작업으로 진행되었습니다.
이 저장소의 스크립트로 확인하지 못한 내용에는 **(미검증)** 이라고 표시했습니다.

## 개요

포트는 네 부분으로 이루어지며, 각각 따로 빌드합니다.

| 계층 | 위치 | 내용 |
| --- | --- | --- |
| 크로스 툴체인 | `toolchain-build/` | Haiku arm64 sysroot, Python 3.14, gn/ninja, clang/lld 19.1.7 (arm64 전용입니다. 미리 빌드된 Haiku arm64 툴체인이 없기 때문입니다) |
| Rust | `rust/` | `aarch64-unknown-haiku` 타깃을 추가한 rustc입니다. Chromium의 Rust는 끌 수 없습니다(`//skia:bridge_rust_side`) |
| 포트 | `port/` | `apply-haiku-port.sh`와 `port-*.py`가 Chromium 트리를 수정합니다. `port/files/`에는 포트가 새로 추가하는 파일이 통째로 들어 있습니다 |
| BeAPI 심 | `haiku_shim/` | `libchromium_haiku.so`, 즉 `BWindow`/`BView` 코드입니다. Chromium의 clang이 아니라 Haiku의 gcc로 빌드합니다 |

arm64 이미지에는 `A0001` runtime_loader TLSDESC 패치(`haiku_kernel_patches/`)도
필요합니다. 이 패치가 없으면 `thread_local`을 쓰는 바이너리가 로드되지 않습니다.
순정 x86_64 Haiku에는 커널 패치가 필요 없습니다.

## 준비물

- **Linux 빌드 호스트.** 기록된 빌드는 Apple Silicon 위의 arm64 Linux
  컨테이너(Ubuntu 24.04)에서 진행했습니다. x86_64는 x86_64 Linux
  호스트(`build-x64.sh`)에서도 빌드할 수 있습니다.
- **depot_tools**는 컨테이너 자체 파일시스템에 두어야 합니다. depot_tools는
  캐시에 `flock()`을 거는데, virtiofs 바인드 마운트에서는 이 호출이 `EAGAIN`으로
  실패합니다.
- **디스크:** Chromium을 받는 데 약 27 GB가 들고, 출력 디렉터리가 추가로
  필요합니다. rustc 빌드에도 약 6 GB가 더 듭니다.
- **시간:** arm64 전체 빌드는 ninja 엣지 약 71,000개로, Apple Silicon Mac에서
  `-j 14`로 약 10시간이 걸립니다. x86_64 `content_shell` 클린 빌드는 약 13,500
  단계이고 몇 시간이 걸립니다. clang/lld 빌드는 두어 시간, rustc는 약 15분입니다.
  메모리 사용량은 측정하지 않았습니다(미검증).
- **arm64:** 크로스 툴(`aarch64-unknown-haiku-*`, gcc)로 구성한 Haiku arm64
  빌드 트리가 필요합니다. `toolchain-build/make-sysroot.sh`가 그 트리의
  `haiku_devel` 패키지와 빌드 결과물로 sysroot를 구성합니다.
- **x86_64:** Haiku의 x86_64 크로스 gcc(13.3.0, Haiku buildtools로 빌드한 것)와,
  `haiku_devel`이 설치된 x86_64 Haiku 시스템에서 복사한 sysroot가 필요합니다.

  ```sh
  # Haiku 머신에서
  cd / && tar cf - boot/system/develop/headers boot/system/develop/lib \
      boot/system/lib boot/system/develop/tools/lib/gcc > haiku-sysroot-x64.tar
  ```

스크립트의 기본값은 원 작성자의 컨테이너 구성을 가리킵니다. 스크립트가 읽는
환경 변수(`SRC`, `SYSROOT`, `RUSTBUILD_DIR`, `RENKU_GEN`, `RENKU_TREE`,
`PYBUILD_DIR` 등)를 설정하거나, 아래처럼 인자를 넘기십시오.
`rust/build-rust-arm64.sh`는 arm64 크로스 툴 위치를 `CT=` 줄에 고정해 두었으므로,
그 줄을 자신의 구성에 맞게 고쳐야 합니다.

## 1. Chromium 154.0.8036.0 받기

```sh
git clone https://chromium.googlesource.com/chromium/tools/depot_tools
export PATH=$PWD/depot_tools:$PATH
mkdir chromium && cd chromium
fetch --nohooks chromium
cd src
git checkout 154.0.8036.0
gclient sync -D --with_branch_heads --with_tags
```

`port/README.md`에는 `fetch --nohooks --no-history chromium`이 기록되어 있습니다.
위의 체크아웃과 동기화 단계는 릴리스 태그를 받을 때 쓰는 depot_tools의 표준
절차이며, 이 저장소에는 적혀 있지 않습니다(미검증).

## 2. 툴체인과 Rust (arm64)

```sh
toolchain-build/build-all-arm64.sh          # sysroot, Python, gn/ninja, clang/lld; 끝난 단계는 건너뜀
rust/build-rust-arm64.sh                    # curl 필요; rustc를 받아 타깃을 추가
rust/install-rust-toolchain.sh <chromium-src>   # third_party/rust-toolchain에 교체 설치
```

`install-rust-toolchain.sh`는 번들된 툴체인을 `third_party/rust-toolchain.orig`로
보관하고, 컴파일러와 그 라이브러리만 교체합니다. Chromium은 crubit의
`cc_bindings_from_rs`를 x86_64 바이너리로만 제공합니다.
`rust/build-crubit-arm64.sh`는 같은 rustc로 arm64 Linux 호스트용 바이너리를
빌드합니다. 새로 빌드할 때 이 단계가 필요한지는 기록되어 있지 않습니다(미검증).

x86_64는 순정 rustc로 빌드하므로 이 단계가 필요 없습니다.

## 3. 포트 적용

```sh
port/apply-haiku-port.sh <chromium-src>
python3 port/port-ozone.py <chromium-src>     # Ozone 플랫폼, ui/ozone/platform/haiku
python3 port/port-x64.py <chromium-src>       # x86_64 전용; x64 분기만 추가하고 arm64는 건드리지 않음
```

`apply-haiku-port.sh`는 다시 실행해도 안전합니다. 실행 순서는 다음과 같습니다.
먼저 `port-build-config.py`, `port-buildconfig-gn.py`, `port-rust-gni.py`를
실행하고, 이어서 소스 수정 스크립트(`port-feature-flags.py`부터 스크립트에 나열된 나머지 `port-*.py`까지)를
실행합니다. 그다음 `port/files/`를 트리에 복사하고, `haiku-port.diff`를
`--forward`로 적용한 뒤 `port-gfx-sources.py`를 실행합니다. 마지막으로
`port-shell-extensions.py`를 실행합니다. 순서 규칙은 하나뿐입니다.
`port-rust-gni.py`가 `port-crubit.py`보다 먼저 실행되어야 합니다.
`haiku-port.diff`의 일부 hunk가 이미 적용되었다고 나오는 것은 정상입니다.
2026-10-25에 154.0.8036.0 클린 체크아웃(x64)에서 이 단계를 거친 뒤 `gn gen`이
성공했습니다.

## 4. BeAPI 심 빌드

BeAPI 서브클래스는 Chromium의 `-fno-rtti` clang 오브젝트 안에 둘 수 없습니다.
libbe가 모든 윈도 메시지에 `dynamic_cast`를 실행하는데, `type_info`가 없으면
크래시가 나기 때문입니다. 그래서 이 클래스들은 **libbe를 빌드한 gcc**로
`libchromium_haiku.so`에 따로 컴파일하고, Ozone `source_set`이
`libs = [ "be", "chromium_haiku" ]`로 링크합니다(`haiku_shim/haiku_shim.h` 참고).
`content_shell`을 링크하기 전에 심을 먼저 빌드하십시오.

**arm64** (스크립트가 없으며, 아래는 기록된 명령입니다):

```sh
CXX=<cross-tools>/bin/aarch64-unknown-haiku-g++
$CXX --sysroot=<sysroot> -O2 -fPIC -c haiku_shim/haiku_shim.cc -o haiku_shim.o
$CXX --sysroot=<sysroot> -shared haiku_shim.o \
    -Wl,-soname,libchromium_haiku.so -Wl,--hash-style=both \
    -Wl,-z,max-page-size=0x1000 \
    -L<sysroot>/boot/system/lib -lbe -lstdc++ -lroot -o libchromium_haiku.so
cp libchromium_haiku.so <sysroot>/boot/system/lib/
cp libchromium_haiku.so <sysroot>/boot/system/develop/lib/
```

- `-fPIC`, `-shared`: ET_DYN 실행 파일에 로드되는 공유 라이브러리이기
  때문입니다.
- `-Wl,-soname,libchromium_haiku.so`: `content_shell`의 `DT_NEEDED`는 빌드
  경로가 아니라 Haiku 로더가 앱의 `lib/`에서 찾을 수 있는 이름만 담아야 합니다.
- `-Wl,-z,max-page-size=0x1000`: gcc는 기본적으로 arm64 세그먼트를 64 KB로
  정렬하는데, Haiku arm64 runtime_loader는 이런 세그먼트를 잘못 매핑하거나
  거부합니다("Could not map image: Bad data"). `llvm-readelf -lW`로
  확인하십시오. text 세그먼트를 뺀 모든 LOAD 세그먼트의 Align이 `0x1000`이어야
  합니다. 같은 이유로 포트의 gn 설정은 Chromium 자체도 `-z max-page-size=4096`으로
  링크합니다.

기록에는 결과물을 sysroot의 `lib/`와 `develop/lib/`에 복사한다고 되어 있습니다.
위의 `-L` 경로는 `make-sysroot.sh`가 만드는 구성을 가정한 것입니다(미검증).

**x86_64:**

```sh
sh haiku_shim/build-shim.sh <sysroot> <cross-tools>/bin/x86_64-unknown-haiku-g++
# 크로스 gcc가 없으면, ssh로 접속할 수 있는 Haiku x86_64 머신에서:
sh haiku_shim/build-shim-vm.sh <ssh-host> <sysroot>
```

두 스크립트 모두 라이브러리를 `<sysroot>/boot/system/lib`에 넣고 `develop/lib`에
링크를 만듭니다.

심의 `Delegate` 인터페이스는 두 컴파일러가 함께 쓰는 vtable입니다. 새 콜백은
기존 슬롯이 밀리지 않도록 맨 뒤에 추가하고, 순수 가상 함수로 만들지 마십시오.
심과 Chromium은 함께 다시 빌드해야 합니다.

## 5. 구성과 빌드

arm64:

```sh
cd <chromium-src>
gn gen out/haiku-arm64 --args='
    target_os="haiku" target_cpu="arm64"
    is_debug=false symbol_level=0
    haiku_sysroot="<sysroot>"
    haiku_gcc_lib_dir="<aarch64-unknown-haiku-gcc -print-file-name=crtbeginS.o 의 디렉터리>"
    use_partition_alloc_as_malloc=false
    enable_backup_ref_ptr_support=false
    use_allocator_shim=false'
ninja -C out/haiku-arm64 -k 0 content_shell
```

x86_64: x86_64 Linux 호스트에서는 `build-x64.sh`가 포트 적용, `gn gen`, `ninja`,
dist 단계를 모두 처리합니다.

```sh
SRC=<chromium-src> SYSROOT=<sysroot> ./build-x64.sh     # SKIP_PORT=1, JOBS, KEEP
```

arm64 Linux 호스트에서는 `build-x64-on-arm64-host.sh`가 같은 일을 합니다.
V8에는 x64 시뮬레이터가 없으므로 `mksnapshot`은 실제 x86-64 Linux 바이너리로
실행되어야 합니다. `setup-x64-host.sh`가 amd64 sysroot와 multiarch libc를
설치하고, 실행은 Rosetta의 binfmt 핸들러(Docker Desktop)가 맡습니다.
qemu-user 8.2에서는 이 바이너리가 크래시합니다. 두 x86_64 스크립트 모두
`use_v8_context_snapshot = false`를 설정하므로, 호스트용으로 Blink를 한 번 더
빌드할 필요가 없습니다.

**할당자 플래그 세 개는 반드시 넣어야 하며, 함께 움직입니다.** PartitionAlloc을
malloc으로 쓰면 x.com에서 V8의 AstValueFactory가 열 번 중 일곱 번꼴로 렌더러를
죽입니다. `allocator.gni`는 BackupRefPtr에 PartitionAlloc을 요구합니다.
PartitionAlloc 없이 할당자 심을 쓰면 glibc 디스패치로 넘어가는데, 이것은
`__libc_malloc`을 호출하므로 Haiku에서 링크되지 않습니다. 조사 기록은
`docs/history/2026-09-v8-astvaluefactory-partitionalloc.md`에 있습니다.

`ninja -k 0`으로 빌드하면 첫 오류에서 멈추지 않고 한 번에 모든 오류를 모을 수
있습니다.

## 6. 패키징

배포할 `RChromium/` 디렉터리를 구성합니다. 들어갈 파일은 `content_shell`(strip한
것), `content_shell.pak`, `icudtl.dat`, `snapshot_blob.bin`(arm64는
`v8_context_snapshot.bin`도 필요), `locales/`, `lib/libchromium_haiku.so`,
`lib/libtest_trace_processor.so`, `fonts/`입니다. `fonts/`는
`packaging/fetch-fonts.sh <dir>/fonts`로 채웁니다. 이 스크립트는 버전을 고정하고
체크섬을 확인한 Noto CJK, 아랍어, 컬러 이모지 폰트를 내려받습니다. x86_64
스크립트의 dist 단계는 이 작업을 자동으로 합니다. 그다음:

```sh
packaging/make-release-tarball.sh <dir> [out]            # arm64 -> rchromium-arm64.tar.gz + .sha256
packaging/x86_64/make-release-tarball.sh <dir> [out]     # x86_64
```

**hpkg.** Haiku x86_64에서는 `packaging/x86_64/make-hpkg.sh <dist> [out]`로
로컬 테스트용 단독 패키지를 만들 수 있습니다. 아이콘과 앱 시그니처가 BFS
속성이라서 Haiku에서 실행해야 합니다. arm64 hpkg를 처음부터 만드는 스크립트는
없습니다. 기록된 방법은 Haiku 머신 없이 할 수 있습니다. Haiku 빌드 트리에 있는
Linux용 `package` 도구로 이전 리비전을 다시 묶습니다.

```sh
package extract rchromium-<old>.hpkg              # 빈 디렉터리에서
# apps/RChromium/content_shell 과 lib/libchromium_haiku.so 교체
# .PackageInfo 의 리비전 올리기
package create -z zlib -2 -C . -i .PackageInfo rchromium-<new>.hpkg
```

(`package create`의 플래그 가운데 `-z zlib -2`를 뺀 나머지는 x86 저장소에
기록된 명령을 따른 것이며, arm64에서는 미검증입니다.) 이 과정에서 BFS 속성은
그대로 유지되었습니다.

- **zstd가 아니라 zlib으로 압축하십시오.** zstd로 압축한 hpkg는 arm64 커널에서
  아무 오류 없이 빈 채로 설치됩니다. 파일의 18-19번째 바이트를 확인하십시오.
  `0001`이면 zlib, `0002`이면 zstd입니다.
- **`vendor`는 정확히 `Haiku Project`여야 합니다.** 그렇지 않으면
  `package_repo`가 저장소 인덱스 생성을 거부합니다.
  (`packaging/x86_64/rchromium.PackageInfo`는 이 규칙을 따르지만, 예전 파일인
  `packaging/Chromium.PackageInfo`는 따르지 않습니다.)
- 큰 링크가 끝날 때마다 `readelf -d`로 확인하십시오. 크로스 빌드한 바이너리의
  `DT_NEEDED`에 sysroot 절대 경로가 들어갈 수 있으며, `patchelf`로 파일 이름만
  남길 수 있습니다.

릴리스 배포는 메인테이너가 합니다.

이미 배포한 패키지로 GitHub 릴리스를 만들면, 릴리스와 패키지 저장소에 정확히
같은 빌드가 들어갑니다:

```sh
packaging/release-from-hpkg.sh --repo-url <패키지 저장소 URL> --title "..." \
    --notes notes.md v<버전>-<리비전> rchromium-<ver>-<rev>-arm64.hpkg \
    rchromium-<ver>-<rev>-x86_64.hpkg
```

각 hpkg가 저장소의 파일과 같은지 확인하고, 풀어서 `install.py`용 tarball을
만든 뒤 릴리스를 만듭니다(이미 있으면 첨부 파일만 바꿉니다). Haiku의
`package` 도구가 필요합니다(`PACKAGE_TOOL`, `PATH`, 또는 빌드 컨테이너 안의
도구를 `PACKAGE_DOCKER` / `PACKAGE_DOCKER_TOOL`로 지정). `--dry-run`은 올리기
직전에 멈춥니다.


## 7. 테스트

`smoke/run.sh`는 Haiku/RenkuOS 디스크 이미지 위에 일회용 qcow2 오버레이를 만들어
QEMU로 부팅합니다. 사용자와 같은 방식으로 패키지를 설치하고, DevTools 프로토콜로
example.com, google.com, news.naver.com을 엽니다. 페이지가 로드되지 않거나
살아남은 렌더러가 없으면 실패로 처리합니다.

```sh
smoke/run.sh <base-image> --arch arm64 --hpkg rchromium-<version>-arm64.hpkg
```

호스트에는 `qemu-system-aarch64`, `qemu-img`, `python3`, `ssh`가 필요합니다.
비밀번호 로그인이 되지 않으므로, 게스트 이미지는 부팅할 때 sshd를 띄우고 사용자의
키를 신뢰해야 합니다(`--key`/`SMOKE_SSH_KEY`, `--user`). 결과는
`smoke/out/<timestamp>/`에 남습니다. 자세한 내용은 `smoke/README.md`를 참고하십시오.
arm64는 처음부터 끝까지 실행해 보았습니다. `--arch x86_64`는 스크립트에 들어
있지만 한 번도 실행하지 않았습니다.

실제 머신에서 ssh로 `screenshot`을 찍으면 검은 화면만 나옵니다. 대신
`--remote-debugging-port`, ssh 터널, `Page.captureScreenshot`을 쓰십시오.
게스트 시계가 1970년으로 돌아가 있으면 테스트 전에 먼저 맞추십시오. 그렇지
않으면 TLS가 `ERR_CERT_DATE_INVALID`로 실패합니다.

## 메모리 압박과 페이지 내려놓기(discard)

Chrome은 메모리가 부족해지면 한동안 보지 않은 탭을 내려놓습니다. R Chromium은
두 포트(x86의 Chromium 114, arm64·x86_64의 154) 모두 이렇게 할 수 없고, 어떤
스위치로도 바뀌지 않습니다.

- **메모리 압박 감시기가 없습니다.** `content/browser/browser_main_loop.cc`의
  `CreateMemoryPressureMonitor()`는 Apple, Windows, Fuchsia, Linux,
  ChromeOS(154에서는 Android도)에서만 `MultiSourceMemoryPressureMonitor`를
  만들고 Haiku에서는 null을 돌려줍니다.
  `SystemMemoryPressureEvaluator::CreateDefaultSystemEvaluator()`에도 Haiku
  경우가 없습니다. 그래서 `MemoryPressureListener`는 아무 신호도 받지 못하고,
  렌더러는 메모리가 부족해도 캐시를 비우거나 V8 GC를 앞당기지 않습니다.
- **탭 관리자가 없습니다.** 브라우저가 content_shell이라
  `chrome/browser/resource_coordinator`와 `performance_manager`가 빌드되지
  않습니다. 그걸 조정하는 Chrome 기능 플래그나 `chrome://discards`는 작동할
  대상이 없습니다. 셸의 `chrome.tabs`는 `discarded: false,
  autoDiscardable: true`만 알려 주고 `tabs.discard`는 없습니다.
- **154에는 기본 동작이 있지만 부르는 곳이 없습니다.** `WebContents::Discard()`
  가 있으나(`features::kWebContentsDiscard` 뒤, Android 외에는 꺼짐)
  `--enable-features=WebContentsDiscard`는 그 확인만 풀어 줍니다. 114에는
  `Discard()`가 없고 `SetWasDiscarded()`만 있습니다.
- **바깥에서도 방법이 없습니다.** 원격 디버깅 포트 없이는(런처는 열지
  않습니다) 스크립트가 브라우저에 닿을 수 없습니다. 렌더러 팀을 죽이는 것은
  창과 대응하지 않고(저메모리 모드에서는 렌더러 둘이 모든 페이지를 맡습니다),
  content_shell은 렌더러가 죽은 페이지를 다시 불러오지 않습니다.

그래서 런처는 경고만 합니다(`packaging/memory-watch.sh`, README "Low-memory
warning"). VAIO P(x86, 저메모리 모드)에서 한 페이지가 `window.open`으로 연 세
창(Wikipedia, Hacker News, BBC News)으로 쟀을 때 사용 메모리가 229 MB와
261 MB 늘었고, 감시 프로세스는 648 KB를 쓰며, 경고는 한 번만 떴고(시험용
기준 1700 MB) 감시는 브라우저와 함께 끝났습니다.

제대로 구현하려면(각 포트 재빌드 필요):

1. **Haiku 평가기.** `components/memory_pressure/system_memory_pressure_evaluator_haiku.{h,cc}`:
   약 5초마다 `get_system_info()`로 여유 메모리(`(max_pages - used_pages) *
   B_PAGE_SIZE`)를 읽어 두 기준(예: 여유 25 %, 12 %) 아래에서 MODERATE /
   CRITICAL을 투표하는 `SystemMemoryPressureEvaluator`(114의 Linux 평가기와
   같은 cooldown). `components/memory_pressure/BUILD.gn`의 `is_haiku`에 넣고,
   `CreateDefaultSystemEvaluator()`에서 `BUILDFLAG(IS_HAIKU)`일 때 돌려주고,
   `CreateMemoryPressureMonitor()`의 `#if`에 `|| BUILDFLAG(IS_HAIKU)`를
   더합니다. 154에는 Haiku용 `base::GetSystemMemoryInfo()`가 이미 있고, 114는
   선언만 있고 정의가 없습니다. 이것만으로도 기존 리스너(Blink·V8 정리, cc와
   Skia 캐시)가 동작합니다.
2. **셸의 discard 처리.** `ShellBrowserMainParts`가 가진
   `base::MemoryPressureListener`가 CRITICAL(그리고 몇 분 이어진 MODERATE)에서
   `Shell::windows()`를 돌며 가장 오래 비활성인 창 하나를 내려놓습니다
   (154는 `GetLastActiveTimeTicks()`, 114는 `GetLastActiveTime()`). 활성
   창, 소리를 내거나 캡처 중인 창, 탐색 중인 창은 빼고, 런처가 스위치로
   넘기는 설정 시간보다 오래 비활성이었던 창만 대상입니다.
   - 154: 포트에서 `kWebContentsDiscard`를 켜고
     `web_contents->Discard(base::DoNothing())`. 탐색 컨트롤러는
     `WasShown()`의 `SetActive()`에서 다시 불러오지만, Haiku에서 다른 창 뒤에
     있기만 한 창은 Aura에 계속 VISIBLE이므로 셸의 활성화 처리에서
     `WasDiscarded()`이면 `GetController().LoadIfNecessary()`를 불러야 합니다.
   - 114: 제자리 discard가 없습니다. 같은 `BrowserContext`로 새
     `WebContents`를 만들어 `CopyStateFrom(&old->GetController(),
     /*needs_reload=*/true)`, `SetWasDiscarded(true)` 한 뒤 `Shell`에 바꿔
     끼우고(`Shell`이 `web_contents_`를 소유하고 창을 거기에 묶으므로
     `Shell::ReplaceWebContents()`가 필요합니다), 창이 활성화될 때
     `LoadIfNecessary()`를 부릅니다. 방문 기록은 남고 입력 내용과 스크롤
     위치는 사라집니다.
3. **알림.** 셸이 페이지를 내려놓을 때 알림을 띄워 빈 창에 놀라지 않게 합니다.
   런처의 경고는 그대로 둡니다.

## 함정

- **출력 디렉터리를 마지막으로 빌드한 것과 같은 `ninja`를 쓰십시오.** 버전이 다른
  ninja가 "build log version is too old; starting over"를 출력하고 약 71,000개
  엣지를 모두 다시 빌드한 적이 있습니다. `third_party/ninja/ninja -n`으로 실행될
  엣지 수를 미리 볼 수 있습니다.
- **어디서나 4 KB 페이지를 쓰십시오**(위의 심 절 참고).
- **Chromium 트리 하나에 아키텍처가 둘입니다.** `apply-haiku-port.sh`를 다시
  실행하면 `port/files/`를 다시 복사하므로, 그 파일을 쓰는 arm64 오브젝트가 모두
  다시 빌드됩니다. x86_64 빌드에서는 `SKIP_PORT=1`로 이를 피할 수 있습니다. 트리를
  마지막으로 포팅한 뒤에 포트가 바뀌었다면 한 번은 전체를 다시 적용해야 합니다.
- **`port/` 아래를 바꾸면 두 아키텍처에 모두 영향이 갑니다.** 둘 다 빌드하고
  확인하십시오.
- **간헐적인 크래시는 여러 번 실행해서 확인해야 합니다.** 비교할 각 변형을 약 열
  번씩, 한 번의 부팅 안에서 번갈아 실행해 측정하십시오(`serve/`에 하네스가
  있습니다).
- **Haiku 실행 파일은 ET_DYN입니다.** 크래시를 심볼화하려면 출력된 이미지 맵에서
  이미지 베이스를 빼고 `aarch64-unknown-haiku-addr2line -Cfpie content_shell
  <offset>`을 실행하십시오. 시그널이라면 출력된 `elr`을 쓰십시오.
- `bash -c` 안에서 `pkill -f "ninja -C out/haiku-x64"`를 실행하면 자기 셸까지
  죽습니다. `pkill ninja`를 쓰십시오.

더 읽을거리: `port/README.md`(`//base`에 필요했던 작업; 9월 초에서 멈춰
있습니다), `rust/README.md`, `docs/X86_64.md`, `docs/SANDBOX.md`,
`docs/EXTENSIONS.md`, `docs/PARITY.md`, `docs/history/`.
