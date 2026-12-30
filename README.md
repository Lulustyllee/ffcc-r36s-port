# Final Fantasy Crystal Chronicles no R36S

Port nativo, sem emulador, do Final Fantasy Crystal Chronicles (GameCube) para portáteis Linux ARM64 baratos como o
R36S.

> **Projeto experimental, desenvolvido com auxílio de IA** ([Claude](https://claude.com/claude-code), da Anthropic). O jogo
> não vem junto: você precisa da ISO do seu próprio disco americano.

*English: a native (non-emulated) port of Final Fantasy Crystal Chronicles for cheap ARM64 Linux handhelds, made with the
help of AI. You need your own US disc image; no game files are included. The docs are in Portuguese.*

![Tela de título no R36S](docs/img/titulo.png)

| Abertura | Combate |
|---|---|
| ![Cenas da abertura](docs/img/abertura.jpg) | ![Combate](docs/img/combate.jpg) |

Todas as imagens foram tiradas do próprio R36S. No combate, o nome do personagem aparece embaralhado porque a fase foi
aberta por um atalho de teste, sem criar personagem.

## Situação

| | |
|---|---|
| Abre, menus e New Game | Funciona |
| Título e menus | 30 fps |
| Combate de teste | 28 a 30 fps |
| Abertura | 25 a 30 fps na maior parte; 16 a 18 na vila à noite |
| Temperatura no combate | 74 a 78 °C |
| Multijogador | Fora do escopo |

O jogo original roda a 30 fps, e esse é o teto do port. Abaixo disso ele fica em câmera lenta.

**Ainda não testado:** o jogo do começo ao fim, criar personagem, salvar e carregar, chefes, sessões longas e outros
aparelhos e sistemas. Se testar algum, conte em [Issues](../../issues).

### Onde foi desenvolvido e testado

Tudo foi feito e medido em **um único aparelho**, este:

| | |
|---|---|
| Aparelho | R36XX, variação ("clone") do R36S. Placa `GameConsole R36XX`, `rockchip,rk3326-r36xx-linux` |
| Chip | Rockchip RK3326, 4 núcleos Cortex-A35 |
| Memória | 1 GB |
| Tela | 640x480 |
| Sistema | [ArkOS4Clone](https://github.com/lcdyk0517/arkos4clone) `20261126`, base Ubuntu 19.10 |
| Kernel | `5.10.252-arkos4clone` |
| Driver de vídeo | Mali-G31 `g29p1`, OpenGL ES 3.2 |
| SDL / PortMaster | 2.32.10 / 2026.06.23-0015 |

Velocidades usadas durante o jogo:

| | No jogo | Máximo do aparelho |
|---|---|---|
| Processador | **1008 MHz** | 1296 MHz |
| Chip gráfico (Mali-G31) | **até 520 MHz** | 520 MHz |
| Memória | **786 MHz** | 786 MHz |

O atalho aplica essas velocidades sozinho no RK3326. Não há overclock: o processador fica até abaixo do máximo, para
esquentar menos. Outros R36S e outros sistemas podem se comportar de forma diferente.

## Como instalar

Você precisa de um portátil ARM de 64 bits com OpenGL ES 3.1, 1 GB de memória, [PortMaster](https://portmaster.games)
instalado e uns 1,5 GB livres no cartão.

1. Baixe o zip em [Releases](../../releases).
2. Extraia o arquivo `Final Fantasy Crystal Chronicles.sh` e a pasta `ffcc` para a pasta de ports do cartão:
   - **ArkOS, ArkOS4Clone, dArkOS, ROCKNIX, Knulli, Batocera:** os dois em `roms/ports`
   - **muOS:** o `.sh` em `ROMS/Ports` e a pasta em `ports`
3. Copie a ISO americana (`.iso`, `.gcm` ou `.rvz`) para `ffcc/gamefiles`.
4. Atualize a lista de jogos, ou reinicie o aparelho, e abra o jogo em Ports.

A primeira abertura mostra uma barra verde enquanto prepara o jogo, cerca de 35 segundos no R36S. As outras são rápidas.

Só foi testado [neste aparelho](#onde-foi-desenvolvido-e-testado). **Se não abrir**, crie uma issue com o aparelho, o sistema e os arquivos
`ffcc/log.txt` e `ffcc/log_anterior.txt`.

### Conferir a ISO

A versão certa é a americana, `GCCE01`, revisão 0. Este projeto não fornece a ISO nem indica onde baixá-la.

O que importa é o executável do jogo (`main.dol`), que é igual em qualquer cópia boa e bate com o
[valor publicado pelo FFCC-Decomp](https://github.com/zcanann/FFCC-Decomp/blob/main/config/GCCE01/build.sha1):

| `main.dol` | 2.227.488 bytes |
|---|---|
| SHA-1 | `ba57add3e93ea97b0a93ed77037173217bc89eaa` |
| MD5 | `ab88e97c97c9e21971e39679bec48b24` |

Esta é a ISO usada nos testes:

| ISO testada | 1.329.932.288 bytes |
|---|---|
| CRC32 | `141aeac0` |
| MD5 | `ecb295826735de110a7cc28666861568` |
| SHA-1 | `8243ac14d733f362e37cc39210903abac08fc6c8` |
| SHA-256 | `cc2dc9984a11f0ec4f51feed707bff0b0b8fb0aae1558792d0b4b7595ff633ef` |

Ela não tem o espaço vazio do fim do disco. Uma cópia completa tem 1.459.978.240 bytes e **hash diferente**, e isso não é
defeito. O mesmo vale para `.rvz`.

## Controles

Posições dos botões no R36S:

| Botão | Função |
|---|---|
| **Fn** | Menu do port. Sem Fn no aparelho, use SELECT |
| **Botão de baixo** | A do GameCube |
| **Botão da esquerda** | B do GameCube |
| **Botão da direita / de cima** | X / Y |
| **R1** | Z |
| **SELECT + START** | Fecha o jogo na hora |

## Menu do Fn

O jogo pausa e mostra três opções: medidor de FPS, medidor de temperatura e sair. As escolhas ficam salvas.

| Menu | Medidores ligados |
|---|---|
| ![Menu do Fn](docs/img/menu_fn.png) | ![Medidores de FPS e temperatura](docs/img/medidores.png) |

## Desempenho

O maior ganho não veio do código do jogo: o menu do sistema prendia o chip gráfico em 200 MHz, de 520 possíveis, e tudo
rodava quase pela metade. O resto veio de reescrever as funções mais pesadas, dividir o trabalho entre os núcleos e
desenhar menos.

Os ajustes, as medições e o que muda na imagem estão em **[docs/DESEMPENHO.md](docs/DESEMPENHO.md)**.

## Como funciona

1. Na primeira abertura, o [gekko-recomp](https://github.com/Producdevity/gekko-recomp) traduz o executável do **seu**
   disco, de PowerPC para ARM64. O resultado fica no seu aparelho.
2. A [Starlet](https://github.com/Producdevity/starlet) faz o papel do hardware do GameCube: gráficos em OpenGL ES, som,
   controle, disco e cartão de memória.
3. [`src/natives.cpp`](src/natives.cpp) troca as funções mais pesadas do jogo por versões feitas para ARM.

Para compilar, veja [docs/COMPILAR.md](docs/COMPILAR.md).

## Uso de IA

O port foi desenvolvido com auxílio de IA: o código deste repositório, os patches, os textos e boa parte dos testes foram
feitos com o Claude, no [Claude Code](https://claude.com/claude-code), dirigido por uma pessoa, que definiu os objetivos e
testou no aparelho. Espere falhas e confira antes de reaproveitar.

## Créditos

Este port só existe por causa do trabalho destas pessoas:

| Projeto | Autoria | Papel aqui | Licença |
|---|---|---|---|
| [gekko-recomp](https://github.com/Producdevity/gekko-recomp) | Producdevity | Tradutor de PowerPC para ARM64 e base de execução | GPL-3.0 |
| [Starlet](https://github.com/Producdevity/starlet) | Producdevity | Hardware do GameCube: vídeo, som, disco, controles | GPL-3.0 |
| [sbc-port-overlay](https://github.com/Producdevity/sbc-port-overlay) | Producdevity | Correção do mapa de botões por aparelho | MIT |
| [FFCC-Decomp](https://github.com/zcanann/FFCC-Decomp) | zcanann e colaboradores | Nomes e estruturas das funções do jogo | CC0-1.0 |
| [h700-ports](https://github.com/kirklandsig/h700-ports) | kirklandsig | Partes do tradutor ARM64 usadas pelo gekko-recomp | GPL-3.0 |
| [SDL2](https://github.com/libsdl-org/SDL) | Sam Lantinga e colaboradores | Janela, som e controles | Zlib |
| [Zstandard](https://github.com/facebook/zstd) | Meta | Leitura de `.rvz` | BSD |
| [PortMaster](https://github.com/PortsMaster/PortMaster-GUI) | Equipe PortMaster | Mapa de botões e atalhos nos portáteis | MIT |
| [Nunito](https://github.com/googlefonts/nunito) | The Nunito Project Authors | Letras do menu | OFL-1.1 |
| [Material Symbols](https://github.com/google/material-design-icons) | Google | Ícones do menu | Apache-2.0 |
| [DejaVu](https://dejavu-fonts.github.io) | Equipe DejaVu | Sinais que faltam na Nunito | Livre (Bitstream Vera) |
| [Spleen](https://github.com/fcambus/spleen) | Frederic Cambus | Fonte incluída no sbc-port-overlay | BSD-2-Clause |

O gekko-recomp e a Starlet também se apoiam na documentação do [Dolphin](https://dolphin-emu.org), no YAGCD e em outras
decompilações, como informam em seus repositórios. Obrigado também a quem mantém o
[ArkOS e o dArkOS](https://github.com/christianhaitian/dArkOS) e o
[ArkOS4Clone](https://github.com/lcdyk0517/arkos4clone), e à comunidade do R36S.

**Final Fantasy Crystal Chronicles** foi criado pela The Game Designers Studio e pela Square Enix e publicado pela Nintendo.

Faltou alguém? Abra uma issue que eu corrijo.

## Licença e aviso legal

O código deste repositório é [GPL-3.0](LICENSE), por usar o gekko-recomp e a Starlet. Fontes e ícones seguem as próprias
licenças, em [`src/ui/LICENCAS.txt`](src/ui/LICENCAS.txt).

Projeto de fã, gratuito e sem ligação com Square Enix ou Nintendo. Marcas, personagens e imagens do jogo pertencem aos seus
donos e aparecem só para mostrar o port funcionando. Nenhum arquivo do jogo é distribuído aqui.
