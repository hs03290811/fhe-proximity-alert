# 동형암호 기반 근접 경보 프로토타입

가해자 GPS와 피해자 GPS를 시간순으로 재생하는 C++ 시연입니다. 중앙 서버가 OpenFHE로 **1km 위치 공개 플래그**를 계산하면 피해자 노드가 플래그를 복호화합니다. 피해자가 해당 프레임의 평문 위치를 공개하면 중앙 서버가 두 관측 위치로 **100m 긴급 여부**를 판정합니다.

## 빌드 및 실행

Linux 또는 macOS에서 C++20 컴파일러(Linux는 GCC 11 이상, macOS는 Xcode Command Line Tools의 Apple Clang), CMake 3.24 이상, Git이 필요합니다. 첫 빌드에서 CMake가 OpenFHE 1.6.1과 의존성을 내려받습니다. OpenFHE 평가 키가 크므로 시연 PC에는 메모리 8GB 이상을 권장합니다.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 6
./scripts/run serve
```

브라우저에서 **http://127.0.0.1:8080**에 접속해 **두 단계 접근**을 재생합니다. 첫 실행에서 시나리오 GPS 파일이 `demo-data/`에 생성됩니다. 포트를 바꾸려면 `./scripts/run serve 8081`로 실행합니다. 서버를 종료할 때는 실행한 터미널에서 Ctrl+C를 누릅니다.

- **두 단계 접근**은 평상시 감시, 1km 대응, 100m 긴급, 이탈, 직접 긴급 재진입을 9개 프레임으로 보여줍니다.
- **1km 대응만**과 **계속 1km 밖**은 각각 긴급 임계값을 넘지 않는 접근과 평문 공개가 한 번도 없는 재생을 보여줍니다.
- **두 경계의 정확한 판정**은 격자상 정확히 1,000m 및 100m인 점과 바로 바깥의 점을 재생합니다.
- **같은 길, 다른 시각**, **여의도 도로 경로**, **경계 근처의 GPS 오차**, **두 단계 접근 · 1초 표본**도 선택할 수 있습니다. 여의도 경로 형상은 OSRM과 OpenStreetMap에서 미리 얻은 데이터입니다. [OpenStreetMap 저작권 및 라이선스](https://www.openstreetmap.org/copyright) · [OSRM Route API](https://project-osrm.org/docs/v5.24.0/api/#route-service)

관제는 시나리오를 선택하면 OpenStreetMap에서 배경 지도 타일을 불러옵니다. 타일 범위는 시나리오의 공개 가해자 경로와 원점으로 정하며 재생 중에는 고정됩니다. 프레임의 위치 마커와 경보 반경은 브라우저에서 그립니다. 인터넷 연결이 없으면 좌표 격자 위에서 계속 재생할 수 있습니다.

입력의 표본 시각과 실제 처리 시간을 화면에 따로 표시합니다. 재생은 암호 평가가 끝나는 순서로 진행하며 재생 속도는 처리 시간에 따라 달라집니다. 일시정지 시에는 진행 중인 프레임이 완료되고 이후 평가가 정지합니다. **처음부터**는 새 실행을 만들고 재생을 시작합니다. 한 번의 평가가 진행 중일 때 실행을 바꾸면 그 결과는 버립니다.

## 검증 실행

```bash
build/proximity_verify --comparator-test
./scripts/run verify boundaries
./scripts/run verify boundary-noise
```

`reports/<시나리오>.html`을 브라우저에서 열면 참거리·관측 격자 거리와 두 기준선, 프레임별 판정 및 처리 시간이 표시됩니다. 같은 데이터가 JSON으로도 저장됩니다. 검증기는 **1km 복호화 결과와 100m 서버 판정**을 둘 다 관측 격자의 평문 기준과 비교하며, 각각의 불일치가 0건일 때 성공을 반환합니다. 참거리 기준의 오탐·미탐과 첫 진입 시각은 별도로 기록합니다.

## 경로와 GPS 파일

시나리오 설정은 [scenarios/index.json](scenarios/index.json)에 있습니다. 원하는 파일을 만든 뒤 생성기에 전달할 수 있습니다.

```bash
./scripts/run generate path/to/scenarios.json path/to/generated-data
PROXIMITY_DATA_DIR=path/to/generated-data ./scripts/run serve
```

시나리오에는 `id`, `title`, 공통 원점 `origin` (경도, 위도), `duration_ms`, `victim`, `offender`가 필요합니다. `sample_ms`의 기본값은 1,000이고 재생 길이는 표본 간격의 배수여야 합니다. 각 노드의 경로는 다음 입력 중 하나로 지정합니다.

- `geojson`은 설정 파일 기준 상대 경로입니다. WGS84 `Point` 또는 `LineString`을 사용합니다. `Feature`로 감싼 경우도 지원합니다.
- `waypoints_m`은 공통 평면의 동쪽·북쪽 좌표 배열입니다. 한 점이면 정지 노드입니다.
- `samples_m`은 경계 시험 등에서 프레임마다 위치를 직접 지정하는 배열입니다.

경로 이동에는 `speed_mps`, `departure_ms`, `stops_ms`를 적용합니다. 정차 구간은 시나리오 시간 기준 `[시작, 끝)`이며 오름차순으로 서로 겹치지 않게 지정합니다. `sigma_m`, `rho`, `seed`는 GPS 잡음을 제어합니다. 설정과 CSV를 함께 보관하면 같은 데이터를 다시 재생할 수 있습니다.

## 실행 경계와 판정 규칙

- 피해자 프로세스는 `private/` GPS 파일과 개인키를 사용합니다. 서버 프로세스는 `public/`의 가해자 GPS와 유닉스 도메인 소켓을 통한 평가 키·프레임 메시지를 사용합니다. `verification/`의 참값은 검증 실행에 필요합니다. 관제 HTTP는 로컬 호스트에 바인딩되며 필요한 웹 파일과 관제 상태를 제공합니다.
- WGS84 지오데식의 거리와 방위각으로 공통 원점의 2차원 AEQD 평면 좌표를 얻습니다. 1m 최근접 격자를 사용하며 각 축의 유효 범위는 `−4095…4095`입니다. 정수 제곱거리 임계값은 `1,000,000m²`와 `10,000m²`이며 양쪽 모두 등호를 포함합니다.
- OpenFHE BinFHE의 `MEDIUM` 프리셋(고전 보안 강도 약 108비트)으로 13비트 좌표 두 쌍을 사용해 제곱거리와 1km 플래그를 계산합니다. 피해자 노드는 실행 ID와 입력 시각에 맞는 플래그만 처리하며 플래그가 1일 때 그 프레임의 위치를 보내고, 0일 때는 좌표 없이 평가 완료를 알립니다. 서버가 같은 프레임의 공개 좌표로 100m 판정을 수행합니다.
- 관제 이벤트는 기관 대응을 모의 표시합니다. 개인정보 경계의 시연은 정의된 프로토콜을 따르는 프로세스를 전제로 합니다. 파일 접근 권한은 실행하는 OS 계정의 권한으로 관리합니다.

[프로젝트 설계](docs/01-project-design.md) · [개발 명세](docs/02-development-spec.md) · [기능 명세](docs/03-functional-spec.md)
