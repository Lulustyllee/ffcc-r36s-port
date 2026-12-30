# Ajustes de desempenho

Medições em um R36XX, variação do R36S (RK3326: quatro Cortex-A35 e Mali-G31), com ArkOS4Clone `20261126`, tela de
640x480 e resolução cheia. O [aparelho completo](../README.md#onde-foi-desenvolvido-e-testado) está no README. O jogo
desenha no máximo 30 quadros por segundo, então cada quadro tem 33 ms.

## Antes e depois

| Cena | Primeira versão | Hoje |
|---|---|---|
| Menus | 26 a 29 fps | **30** |
| Abertura, maior parte | 10 a 25 | **25 a 30** |
| Abertura, vila à noite | 5 no pior momento | **16 a 18** |
| Combate de teste | não medido | **28 a 30** |

São médias de 5 segundos. "Primeira versão" foi medida com o menu do sistema fechado, portanto já com o chip gráfico no
máximo.

## 1. Sistema

**Chip gráfico preso em 200 MHz.** Ao abrir um jogo, o menu do ArkOS4Clone deixava o limite do Mali em 200 MHz, de 520, e
não devolvia. O atalho agora restaura o máximo. Abrindo pelo menu, sem outra mudança no jogo:

| Cena | A 200 MHz | A 520 MHz |
|---|---|---|
| Título e menu | 12 a 16 fps | 30 |
| Começo da abertura | 19 | 30 |
| Vila à noite | 11 | 16 a 18 |

Lição para outros ports: meça abrindo o jogo pelo menu, como o jogador faz. Por SSH, com o menu fechado, o problema não
aparecia.

**Processador limitado a 1008 MHz.** A 1296 MHz o aparelho chegava a 82 a 84 °C no combate e o sistema reduzia a velocidade
sozinho. A 1008 MHz ele fica entre 74 e 78 °C e a velocidade é estável.

**Memória com mínimo de 786 MHz**, para não oscilar durante o jogo.

**Leitura do cartão sem imitar o disco.** O port reproduzia a lentidão do leitor do GameCube. Lendo na velocidade do cartão,
as paradas até o título caíram de 14 para 5 segundos, e carregar New Game foi de 9,5 para 4,5.

O atalho desfaz as mudanças de processador, memória e temperatura ao sair, e só mexe nelas no RK3326.

## 2. Divisão entre os núcleos

- O jogo, a leitura dos comandos gráficos, o OpenGL, a exibição e o som rodam em linhas separadas.
- **O jogo não espera mais o quadro terminar.** `CGraphic::Flip` só marca o fim, e a lógica do quadro seguinte já começa.
- **Recuperação de atraso.** Um quadro atrasado empurrava todos os outros; agora os próximos recuperam até dois sinais de
  tela.
- A linha gráfica acorda por lotes, e não a cada pedaço de comando.

## 3. Funções reescritas para ARM

Estão em [`src/natives.cpp`](../src/natives.cpp), com NEON. Na versão de testes, a opção `FFCC_CHECK_NATIVES=1` roda a
original junto e conta as diferenças.

| Parte | O que mudou |
|---|---|
| Personagens | Deformação dos modelos (skinning) |
| Mapa | Descarta as peças fora da tela: mais da metade das desenhadas não aparecia |
| Árvore do mapa | Nós vizinhos com as mesmas luzes e sombras reaproveitam a configuração |
| Colisão | Testa quatro objetos por vez e pula os distantes |
| Busca entre objetos | Ignora pares longe demais para importar |
| Água e peças animadas | Mistura de vértices |
| Som | Eco (reverb) da biblioteca do GameCube |
| Matemática | Seno, cosseno, matrizes e teste de visão |

## 4. Menos trabalho gráfico

| Efeito | Antes | Agora |
|---|---|---|
| Névoa em volta do cálice | Várias cópias da tela por quadro | Um só desenho, que lê a profundidade direto do chip |
| Mapas de luz | Refeitos a cada quadro | A cada quatro quadros, e só se mudarem |
| Sombra do cenário | A cada quadro | Quadro sim, quadro não |
| Pelos | Oito camadas | Quatro |
| Efeitos de refração | Uma cópia da tela cada | Uma cópia dividida por todos |
| Imagem final | Copiada | Trocada, sem cópia |

**O que isso muda na imagem:** os pelos ficam um pouco menos densos, luzes e sombras em movimento podem atrasar alguns
quadros, e o filtro vertical do GameCube, que suavizava a imagem para TV, não é aplicado.

## 5. Compilação

- Otimizada para o Cortex-A35, com ThinLTO e perfil de uso real (`pgo/ffcc.profdata`).
- `config/layout.list` tira do caminho os trechos do jogo que quase nunca rodam, para o código quente caber melhor no cache.
- Os programas gráficos conhecidos são preparados na primeira abertura, para não engasgar durante o jogo.

## Correções necessárias para o jogo funcionar

1. **Som:** reconhecer o microcódigo de áudio deste jogo e permitir religá-lo; sem isso, New Game travava.
2. **Pelos:** aceitar cópias de textura com passo menor que a largura.
3. **Água e relevo:** matrizes indiretas dinâmicas e a soma da etapa anterior.
4. **Abertura:** usar a última tangente conhecida em modelos que só trazem a normal.

## O que ainda pesa

Cada ordem de desenho custa cerca de 0,05 ms de processador na linha do OpenGL. Cenas com mais de umas 600 ordens, como a
vila à noite, passam dos 33 ms. O próximo passo é baratear ou juntar essas ordens.

## Opções para testar

| Variável | Efeito |
|---|---|
| `FFCC_CPU_MAX=1200000` | Outro limite do processador, em kHz (só RK3326) |
| `FFCC_SLOW_DISC=1` | Volta a imitar o leitor de disco |
| `GCRT_HALF=1` | Metade da resolução 3D |
| `FFCC_NO_DOF=1` | Sem desfoque de distância |
