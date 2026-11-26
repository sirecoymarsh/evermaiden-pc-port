# 에버메이든 PC 포팅 도구

소장한 에버메이든 Switch 일본판 v0에서 한국어 Windows x64판을 만듭니다. 오프라인 도구에 Python, 컴파일러, 한국어 패치가 함께 들어 있습니다. 게임을 실행할 PC에는 x86-64-v3 지원 CPU와 Vulkan 그래픽 드라이버가 필요합니다.

[Windows용 포팅 도구 다운로드](https://github.com/sirecoymarsh/evermaiden-pc-port/releases/latest/download/EverMaiden-PC-Port-Windows-x64.zip) · [릴리스 및 SHA-256](https://github.com/sirecoymarsh/evermaiden-pc-port/releases/latest) · [상세 사용법](port-kit/사용법.md)

## 원작 PC 한글판에 콘솔 추가 시나리오 이식

같은 ZIP을 모두 풀고 **원작 PC판 추가 노벨 이식.cmd**를 실행하세요. **포팅된 PC판에서 추출**을 선택하면 방금 만든 Windows판에서 자료를 가져옵니다. 소유한 스위치 ROM을 직접 지정할 수도 있습니다. 원작 PC 한글판 폴더와 자료 원본을 선택해 개인 패치를 만든 뒤 **개인 패치 적용**으로 설치하세요.

《조각을 이어 붙인 꿈》과 《무지의 지》를 원작 PC판에서 읽을 수 있고, 《악몽과 구제》에는 일본어 음성 31개가 추가됩니다. 기존 루크 엑스트라는 첫 번째 항목에 있습니다. 한글·일본어 네이티브 출력만 적용하거나 직전 설치 단계로 복원할 수도 있습니다. [원작 PC판 이식 사용법](pc-original/추가%20노벨%20사용법.md) · [이식 도구만 다운로드](https://github.com/sirecoymarsh/evermaiden-pc-port/releases/latest/download/EverMaiden-Original-PC-Extras.zip)

## 처음 만들 때

1. Windows용 포팅 도구 ZIP을 모두 풀고 **에버메이든 PC 포팅 만들기.cmd**를 실행합니다.
2. 원본 NSP, NSP 하나가 들어 있는 RAR·ZIP·7z, 또는 `exefs`와 `romfs`가 들어 있는 원본 추출 폴더를 선택합니다.
3. 새 설치 폴더를 지정합니다. 원본을 처음 추출할 때는 본인의 로컬 `prod.keys` 파일 경로를 입력합니다.
4. **한국어 UI와 영상**, **한국어 시나리오** 질문에서 각각 Enter를 누르면 메뉴·글꼴·시나리오·지도·알림과 한국어 오프닝 1편·엔딩 3편이 설치됩니다. 영상은 완성된 MP4를 바로 복사하므로 설치할 때 인코더나 전용 GPU가 필요하지 않습니다.
5. 완료되면 새 설치 폴더의 **evermaiden.exe**를 실행합니다.

| 사용 단계 | `prod.keys` 필요 여부 |
| --- | --- |
| NSP 또는 압축 파일에서 처음 추출 | 본인의 로컬 키 파일 필요 |
| 기존 `exefs`·`romfs` 추출본으로 포팅 | 필요 없음 |
| 완성한 Windows판 실행 | 필요 없음 |

## 개발용 소스

개발용 ZIP에는 소스와 한국어 UI·영상·시나리오·지도 패치가 들어 있습니다. Git 체크아웃으로 작업할 때는 개발용 ZIP의 `port-kit/korean-ui-pc.kpatch`를 체크아웃의 같은 경로에 복사하세요. 배포 묶음을 다시 만들 때에는 개발용 ZIP의 `pc-original/python`도 같은 경로에 복사하세요. [개발용 소스 ZIP](https://github.com/sirecoymarsh/evermaiden-pc-port/releases/latest/download/EverMaiden-PC-Port-Source.zip)

## 이번 빌드의 변경 사항

클로드의 분기 처리와 종료된 게임 스레드 회수 수정을 포함합니다. 음악·CG·장면 감상은 같은 곡명 칸에서 한국어 가사를 이어서 표시합니다. 전체 CG에서는 가사가 위쪽에 나옵니다. 환경 설정의 **편의 기능**은 F1으로도 열 수 있습니다. 검수의 **처음 상태로 보기**는 목록 맨 아래에서 확인을 거쳐 실행됩니다. Windows 실행 파일과 게임 창에는 알루에트 아이콘이 들어갑니다.

## 실행 검증

일본판 v0 추출본과 포팅 도구로 Windows판을 빌드했습니다. 한국어 UI·영상 247개, 시나리오 183개, 지도 19개의 해시가 검수본과 일치했습니다. 설치본에서 감상 탭 사이의 가사 전환, 검수 초기화 확인창, 게임 창의 알루에트 아이콘을 확인했습니다. 원작 PC판 추가 노벨 도구로 개인 패치를 만들고, 별도 시험 폴더에서 적용과 복원을 확인했습니다.

정적 재컴파일 기반과 서드파티 라이선스는 소스에 함께 보관합니다. [LASRecomp](https://github.com/peiikai/LASRecomp) · [프로젝트에 포함된 LASRecomp 라이선스](LICENSE-LASRecomp) · [hactool](https://github.com/SciresM/hactool) · [xdelta3](https://github.com/jmacd/xdelta)
