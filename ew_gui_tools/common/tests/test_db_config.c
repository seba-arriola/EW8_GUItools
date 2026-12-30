#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ewgui/db.h"

static void write_file(const char *path, const char *content)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(fd >= 0);
    assert(write(fd, content, strlen(content)) == (ssize_t)strlen(content));
    close(fd);
}

int main(void)
{
    const char *path = "/tmp/opencode/ewgui_db_cfg.env";
    const char *content =
        "# credenciales de prueba\n"
        "\n"
        "DB_HOST = 127.0.0.1\n"
        "DB_PORT=5435\n"
        "DB_NAME = \"csn_hypo\"\n"
        "DB_USER='csn'\n"
        "DB_PASSWORD=secreto\n"
        "OTRA_CLAVE=ignorada\n";
    EwGuiDbConfig cfg;

    /* Entorno limpio para que el archivo mande */
    unsetenv("DB_HOST");
    unsetenv("DB_PORT");
    unsetenv("DB_NAME");
    unsetenv("DB_USER");
    unsetenv("DB_PASSWORD");
    unsetenv("INGEST_LOCAL_SOLUTIONS");

    write_file(path, content);

    /* --- carga desde archivo .env legado (espacios, = sin espacios, comillas) --- */
    assert(ewguidb_config_load(path, &cfg) == 0);
    assert(strcmp(cfg.host, "127.0.0.1") == 0);
    assert(strcmp(cfg.port, "5435") == 0);
    assert(strcmp(cfg.name, "csn_hypo") == 0);
    assert(strcmp(cfg.user, "csn") == 0);
    assert(strcmp(cfg.password, "secreto") == 0);
    assert(cfg.ingest_local_solutions == 1);

    /* --- carga desde formato .d centralizado (hypodb.d en red + modo estacion) --- */
    write_file(path,
               "# hypodb.d centralizado\n"
               "MyModuleId MOD_HYPODB\n"
               "DbHost 10.20.30.40   # servidor PostgreSQL remoto\n"
               "DbPort 5432\n"
               "DbName csn_hypo_red\n"
               "DbUser analista\n"
               "DbPassword \"cl#ave con espacios\"\n"
               "IngestLocalSolutions 0 # modo estacion de trabajo\n");
    assert(ewguidb_config_load(path, &cfg) == 0);
    assert(strcmp(cfg.host, "10.20.30.40") == 0);
    assert(strcmp(cfg.port, "5432") == 0);
    assert(strcmp(cfg.name, "csn_hypo_red") == 0);
    assert(strcmp(cfg.user, "analista") == 0);
    assert(strcmp(cfg.password, "cl#ave con espacios") == 0);
    assert(cfg.ingest_local_solutions == 0);

    /* --- resolucion por defecto via EW_PARAMS/hypodb.d --- */
    {
        const char *dpath = "/tmp/opencode/hypodb.d";
        const char *old_ewp = getenv("EW_PARAMS");
        char saved_ewp[512] = "";
        if (old_ewp)
            snprintf(saved_ewp, sizeof(saved_ewp), "%s", old_ewp);

        write_file(dpath,
                   "DbHost 192.168.1.99\n"
                   "DbPort 5435\n"
                   "DbName csn_hypo\n"
                   "DbUser csn\n"
                   "DbPassword csnpass\n"
                   "IngestLocalSolutions 1\n");
        setenv("EW_PARAMS", "/tmp/opencode", 1);
        assert(ewguidb_config_load_default(&cfg) == 0);
        assert(strcmp(cfg.host, "192.168.1.99") == 0);
        assert(cfg.ingest_local_solutions == 1);
        assert(ewguidb_config_load("1", &cfg) == 0);
        assert(strcmp(cfg.host, "192.168.1.99") == 0);
        unlink(dpath);

        if (saved_ewp[0])
            setenv("EW_PARAMS", saved_ewp, 1);
        else
            unsetenv("EW_PARAMS");
    }

    /* --- la variable de entorno tiene precedencia --- */
    setenv("DB_HOST", "envhost", 1);
    setenv("INGEST_LOCAL_SOLUTIONS", "1", 1);
    assert(ewguidb_config_load(path, &cfg) == 0);
    assert(strcmp(cfg.host, "envhost") == 0);
    assert(strcmp(cfg.name, "csn_hypo_red") == 0);
    assert(cfg.ingest_local_solutions == 1);
    unsetenv("DB_HOST");
    unsetenv("INGEST_LOCAL_SOLUTIONS");

    /* --- IngestLocalSolutions invalido -> error --- */
    write_file(path,
               "DbHost 127.0.0.1\nDbPort 5435\nDbName n\nDbUser u\nDbPassword p\n"
               "IngestLocalSolutions 2\n");
    assert(ewguidb_config_load(path, &cfg) == -1);

    /* --- clave obligatoria ausente --- */
    write_file(path, "DB_HOST=127.0.0.1\nDB_PORT=5435\n");
    assert(ewguidb_config_load(path, &cfg) == -1);

    /* --- puerto no numérico --- */
    write_file(path,
               "DB_HOST=h\nDB_PORT=abc\nDB_NAME=n\nDB_USER=u\nDB_PASSWORD=p\n");
    assert(ewguidb_config_load(path, &cfg) == -1);

    /* --- archivo inexistente y sin entorno --- */
    assert(ewguidb_config_load("/tmp/opencode/no_existe_db.env", &cfg) == -1);

    unlink(path);
    return 0;
}
