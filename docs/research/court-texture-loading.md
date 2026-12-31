# Entrada da quadra e preparação de texturas

Comparação do caminho Vulkan de Longshot (GPL-3.0, `aa910cb650`) e mkw-recomp (MIT, `8bd338a45d`), em 10 de dezembro de 2026. As medições das referências pertencem aos jogos e ao hardware indicados por seus autores.

## Quando a textura fica pronta

| | Longshot | mkw-recomp |
|---|---|---|
| Sinal para começar | Aprende quais texturas um desenho usou logo após a carga. Salva uma assinatura da textura combinada com sua posição na memória do jogo. Na próxima carga reconhece candidatas já anunciadas. | O registro de uma textura no descritor NVN pode enfileirar sua preparação em uma thread. Funciona na primeira visita. A opção fica desligada por padrão. |
| Onde cabe o trabalho | A thread de replay aproveita quadros leves. O padrão concede 12 ms depois de um quadro com menos de 200 chamadas de desenho. Aguarda 1 s após o anúncio e reserva 256 MiB no orçamento do cache. | O modo completo aguarda 300 ms após o registro e limita o trabalho antecipado a um lote pendente na GPU. Pausa durante a corrida. O modo `create` antecipa apenas a criação e alocação da imagem. |
| Limite observado | O histórico só ajuda quando o jogo anuncia novamente a textura e há uma janela antes do desenho. Um endereço diferente pode gerar uma nova entrada. | Na apresentação de uma pista, 771 de 784 texturas haviam sido registradas mais de 1 s antes do uso. Em testes na RX 6700 XT o pior quadro passou de cerca de 125 para 70 ms, ao custo de até 2,7 GB adicionais de VRAM. |
| Proteção da imagem | Uma assinatura serve para escolher candidatos. O upload ainda lê os dados do jogo. O cache de imagens ASTC finalizadas usa uma verificação separada de conteúdo e formato para reaproveitar imagens entre endereços. | Confere se houve escrita após a preparação. Uma textura alterada volta a ser carregada. Se o replay já criou a imagem, a thread descarta sua duplicata depois de concluir o lote. |

Fontes do Longshot. [Seleção e limites](https://git.magicbean.dev/MagicBeanDev/Longshot/src/commit/aa910cb650cbdaf2ed54692e025b87d6bc74b4de/gpu/vk/texture_ahead.h), [integração no replay](https://git.magicbean.dev/MagicBeanDev/Longshot/src/commit/aa910cb650cbdaf2ed54692e025b87d6bc74b4de/gpu/vk/vk_texture.cpp#L5408), [reuso de ASTC](https://git.magicbean.dev/MagicBeanDev/Longshot/src/commit/aa910cb650cbdaf2ed54692e025b87d6bc74b4de/gpu/vk/astc_reuse.h).

Fontes do mkw-recomp. [Preparação após o registro](https://github.com/adriadam10/mkw-recomp/blob/8bd338a45dbf8df1645397f0fa403c5ed8fa1c6e/runtime/gfx/vk/tex/vk_tex_prefetch.c), [resultados e opções](https://github.com/adriadam10/mkw-recomp/blob/8bd338a45dbf8df1645397f0fa403c5ed8fa1c6e/runtime/gfx/vk/tex/README.md).

## Custo que sobra no primeiro uso

Longshot divide o trabalho de computação de grandes texturas ASTC por quantidade de texels e submete os lotes em ordem. A CPU pode gravar o lote seguinte enquanto a GPU executa o anterior. O slot tem um limite de 64 buffers, com espera ao esgotá-los. Isso limita a duração de cada submissão. O desenho que usa os dados ainda depende da conclusão do upload. [Envio dos lotes](https://git.magicbean.dev/MagicBeanDev/Longshot/src/commit/aa910cb650cbdaf2ed54692e025b87d6bc74b4de/gpu/vk/vk_replay.cpp#L10834).

O mkw-recomp usa ASTC nativo quando a placa e o formato permitem. Em outras placas, o caminho automático decodifica os blocos por compute. Pode gravar a saída RGBA8 ou recomprimir em blocos BC. Para texturas grandes, divide também entre threads a reorganização das linhas que saem da memória do jogo. A opção de diagnóstico compara a decodificação da GPU com a referência da CPU. Recompressão BC envolve outra avaliação de qualidade, especialmente para transparência e detalhes finos. [Decodificação](https://github.com/adriadam10/mkw-recomp/blob/8bd338a45dbf8df1645397f0fa403c5ed8fa1c6e/runtime/gfx/vk/tex/vk_astc.c), [preparação dos dados e teste de pixels](https://github.com/adriadam10/mkw-recomp/blob/8bd338a45dbf8df1645397f0fa403c5ed8fa1c6e/runtime/gfx/vk/tex/vk_tex_upload.c).

## Mario Tennis Fever

No MTF o registro NVN escreve o descritor. O replay cria a imagem no primeiro uso e prepara as camadas e níveis de mipmap necessários. Na rota de treino, a decodificação ASTC paralela já reduziu a maior pausa de 3,56 s (serial) para 2,29 e 2,52 s (automático). Os 557,57 MiB daquele quadro são bytes no formato de origem contabilizados por `upload_level`. A expansão para RGBA8 muda o tamanho da cópia Vulkan. [Registro NVN](../../runtime/gfx/nvn/nvn_descpool.c), [preparação da imagem](../../runtime/gfx/vk/vk_tex.c), [medições do executável](../tested/README.md).

### Quanto trabalho o jogo anuncia antes da pausa

Em 10/12/2026, executei a rota `practice-vk.txt` com save vazio em Windows 11, i9-11900K e RTX 5080, driver 621.47. Usei uma cópia instrumentada da compilação baseada em `dadc17f`, com a decodificação ASTC paralela. O diagnóstico marcou o registro de cada descritor, as faixas do contador de bytes de cada upload e o instante da apresentação anterior ao pico. O cruzamento usou o serial do pool, o endereço do armazenamento, alvo, formato, dimensões, níveis e amostras. Para chaves registradas várias vezes usei o último registro anterior ao upload. O executável de teste do jogador fica livre dessas marcações.

| Quadro 2030 da rota instrumentada | Uploads | MiB no formato de origem |
|---|---:|---:|
| Total do quadro | 573 | 557,57 |
| Primeiro upload da imagem, registro pelo menos 1 s antes da apresentação anterior | 482 | 432,10 |
| Desses, BC1 sRGB, BC4 UNORM ou BC5 SNORM | 453 | 399,49 |
| Desses, ASTC decodificado na CPU | 2 | 16,56 |
| Sem registro correspondente pela chave medida, em todo o quadro | 62 | 107,06 |

Para o MTF, o primeiro experimento é antecipar as imagens BC anunciadas durante a carga, com limites de tempo e memória. Criar a imagem e fazer o upload são etapas que podem ser avaliadas separadamente. O registro mostra que o descritor existe. A leitura antecipada dos pixels também exige confirmar que o armazenamento continua válido, detectar escritas posteriores da CPU e respeitar cópias e escritas da GPU. O primeiro uso precisa conseguir concluir a preparação quando a antecipação não for possível.

Medir a primeira visita e a repetição da mesma quadra separadamente, comparando a maior pausa, o tempo total até aparecer a quadra, os MiB antecipados que realmente foram usados, o pico de VRAM e o resultado da imagem. Isso distingue redução percebida pelo jogador de simplesmente deslocar a pausa para o quadro anterior. O histórico seletivo do Longshot passa a valer um teste se muitos candidatos forem descartados sem uso. O compute ASTC continua sendo um experimento independente, com RGBA8 e comparação de pixels possíveis antes de considerar recompressão.

### Resultado do teste de preparação antecipada

Na mesma máquina e rota, uma compilação de diagnóstico contabilizou 1,75 s na preparação da leitura da memória das texturas durante o quadro de 557,57 MiB. A criação das imagens levou cerca de 57 ms e a reorganização das linhas, 52 ms. A versão anterior consultava a residência das páginas antes de ler texturas em pools de importação adiada. Com a leitura direta dos dados do jogo, a pausa passou de 2,33 e 2,70 s para 0,61 e 0,69 s. [Comparações com a compilação anterior](../tested/README.md).

Também testei uma cópia do executável com a criação antecipada das imagens BC1, BC4 e BC5 no intervalo entre apresentações, com orçamento de 1,5 ms por apresentação. O primeiro desenho ainda enviava os pixels à GPU. As pausas foram de 0,57 e 0,68 s. Ao fim de cada execução a GPU mantinha mais 128 MiB alocados. As imagens criadas antecipadamente e ainda sem uso ocupavam 116 e 119 MiB. O executável distribuído inclui a leitura direta. O ganho adicional da criação antecipada foi pequeno diante da variação entre execuções e do custo em VRAM.

### Partes pretas na apresentação do jogador

No mkw-recomp, arbustos apareciam pretos porque a cópia que preenchia o nível 11 de uma textura de terreno havia sido pulada. No MTF, os postes da quadra já apareceram pretos quando o shader de iluminação recebeu uma textura substituta após a falha na criação de uma vista cúbica. Uma captura da apresentação do jogador que mostre o defeito permitiria identificar o desenho que escreveu o pixel preto, a vista e o nível de mipmap que ele amostrou, e a cópia ou o desenho que preencheu essa imagem. A causa específica do uniforme ou da quadra segue em aberto. [Cópias de níveis no mkw-recomp](https://github.com/adriadam10/mkw-recomp/blob/8bd338a45dbf8df1645397f0fa403c5ed8fa1c6e/runtime/gfx/vk/tex/vk_tex_upload.c), [histórico gráfico do MTF](../dev/symptoms.md).
