# hypodb_ingest — ingesta hipocentral a PostgreSQL y fuente UNICA de conexion
# a la base de datos para todos los modulos GUI (csnhypodbpQT, csnrvQT,
# csnstaevdispQT). Ver docs/HYPODB.md y ew_gui_tools/hypodb/.
MyModuleId MOD_HYPODB
InRing HYPO_RING
InRingRef HYPO_RING_REF
InRingConf HYPO_RING_REF2
InPickRing PICK_RING

# Conexion PostgreSQL centralizada (puede apuntar a otra maquina en red).
# Las variables de entorno DB_HOST/DB_PORT/DB_NAME/DB_USER/DB_PASSWORD e
# INGEST_LOCAL_SOLUTIONS tienen precedencia si estan definidas.
DbHost 127.0.0.1
DbPort 5439
DbName csn_hypo
DbUser csn
DbPassword csn

# Politica de escritura a la BD:
#   1 = Servidor principal: escribe todas las soluciones y magnitudes
#       determinadas localmente en los anillos.
#   0 = Estacion de trabajo de analista: NO envia soluciones automaticas
#       locales a la BD; solo lee eventos desde la BD y escribe las soluciones
#       procesadas y confirmadas manualmente con el boton "Confirm".
IngestLocalSolutions 1

GroupPickTolSec 0.1
GroupMinMatchPicks 3
EventLoadHours 24
PickMatchTolSec 0.05
HeartBeatInt 30
LogFile 1
Debug 1
