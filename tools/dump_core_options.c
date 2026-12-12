// gcc -O2 -Wall dump_core_options.c -o dump_core_options -ldl

#include "../third_party/libretro/libretro.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

static bool probe_only = false;

static void finish_options(void)
{
    // Probes run in their own process. Leave as soon as the complete table is
    // available, before cores initialize graphics or require more callbacks.
    if (probe_only)
    {
        fflush(stdout);
        _Exit(EXIT_SUCCESS);
    }
}

static void ignore_log(enum retro_log_level level, const char *format, ...)
{
    (void)level;
    (void)format;
}

// print options
static bool options_found = false;

static void print_legacy_variables(const struct retro_variable *vars) {
    printf("=== Legacy Core Options (SET_VARIABLES) ===\n\n");
    for (size_t i = 0; vars[i].key != NULL; i++) {
        options_found = true;
        printf("Key: %s\n", vars[i].key);
        if (vars[i].value) {
            /* Format is usually "Description; val1|val2|val3" */
            const char *semi = strchr(vars[i].value, ';');
            if (semi) {
                printf("  Description: %.*s\n", (int)(semi - vars[i].value), vars[i].value);
                const char *choices = semi + 1;
                while (*choices == ' ') choices++;
                printf("  Accepted Values: %s\n", choices);
            } else {
                printf("  Raw Value: %s\n", vars[i].value);
            }
        }
        printf("\n");
    }
    finish_options();
}

static void print_v1_options(const struct retro_core_option_definition *defs) {
    printf("=== Core Options V1 (SET_CORE_OPTIONS) ===\n\n");
    for (size_t i = 0; defs[i].key != NULL; i++) {
        options_found = true;
        printf("Key: %s\n", defs[i].key);
        if (defs[i].desc)          printf("  Label: %s\n", defs[i].desc);
        if (defs[i].info)          printf("  Info:  %s\n", defs[i].info);
        if (defs[i].default_value) printf("  Default: %s\n", defs[i].default_value);
        
        printf("  Accepted Values:\n");
        for (size_t j = 0; j < RETRO_NUM_CORE_OPTION_VALUES_MAX && defs[i].values[j].value != NULL; j++) {
            if (defs[i].values[j].label) {
                printf("    - %s (%s)\n", defs[i].values[j].value, defs[i].values[j].label);
            } else {
                printf("    - %s\n", defs[i].values[j].value);
            }
        }
        printf("\n");
    }
    finish_options();
}

static void print_v2_options(const struct retro_core_options_v2 *v2) {
    printf("=== Core Options V2 (SET_CORE_OPTIONS_V2) ===\n\n");
    if (!v2 || !v2->definitions) return;

    for (size_t i = 0; v2->definitions[i].key != NULL; i++) {
        const struct retro_core_option_v2_definition *def = &v2->definitions[i];
        options_found = true;
        printf("Key: %s\n", def->key);
        if (def->category_key)  printf("  Category: %s\n", def->category_key);
        if (def->desc)          printf("  Label:    %s\n", def->desc);
        if (def->info)          printf("  Info:     %s\n", def->info);
        if (def->default_value) printf("  Default:  %s\n", def->default_value);

        printf("  Accepted Values:\n");
        for (size_t j = 0; j < RETRO_NUM_CORE_OPTION_VALUES_MAX && def->values[j].value != NULL; j++) {
            if (def->values[j].label) {
                printf("    - %s (%s)\n", def->values[j].value, def->values[j].label);
            } else {
                printf("    - %s\n", def->values[j].value);
            }
        }
        printf("\n");
    }
    finish_options();
}

// environment callback
static bool core_environment_callback(unsigned cmd, void *data) {
    switch (cmd) {
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
            ((struct retro_log_callback *)data)->log = ignore_log;
            return true;

        case RETRO_ENVIRONMENT_GET_LANGUAGE:
            *(unsigned *)data = RETRO_LANGUAGE_ENGLISH;
            return true;

        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
            return true;

        case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
            if (data) *(unsigned *)data = 2; /* Tell core we support V2 */
            return true;

        case RETRO_ENVIRONMENT_SET_VARIABLES:
            if (data) print_legacy_variables((const struct retro_variable *)data);
            return true;

        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
            if (data) print_v1_options((const struct retro_core_option_definition *)data);
            return true;

        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL:
            if (data) {
                const struct retro_core_options_intl *intl = (const struct retro_core_options_intl *)data;
                if (intl->us) print_v1_options(intl->us);
            }
            return true;

        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
            if (data) print_v2_options((const struct retro_core_options_v2 *)data);
            return true;

        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
            if (data) {
                const struct retro_core_options_v2_intl *intl = (const struct retro_core_options_v2_intl *)data;
                if (intl->us) print_v2_options(intl->us);
            }
            return true;

        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        case RETRO_ENVIRONMENT_GET_LIBRETRO_PATH:
            if (data) *(const char **)data = "."; /* Provide dummy path so cores don't abort */
            return true;

        case RETRO_ENVIRONMENT_GET_CAN_DUPE:
            if (data) *(bool *)data = true;
            return true;

        default:
            return false;
    }
}

int main(int argc, char **argv) {
    if (argc < 2 || argc > 4 || (argc > 2 && strcmp(argv[2], "--probe") != 0)) {
        fprintf(stderr, "Usage: %s <path_to_core.so> [--probe [content]]\n", argv[0]);
        return EXIT_FAILURE;
    }

    probe_only = argc > 2;
    const char *core_path = argv[1];
    void *handle = dlopen(core_path, RTLD_LAZY);
    if (!handle) {
        fprintf(stderr, "Failed to load core '%s': %s\n", core_path, dlerror());
        return EXIT_FAILURE;
    }

    /* Load required Libretro symbols */
    void (*retro_set_environment)(retro_environment_t) = dlsym(handle, "retro_set_environment");
    void (*retro_init)(void)                           = dlsym(handle, "retro_init");
    void (*retro_deinit)(void)                         = dlsym(handle, "retro_deinit");

    if (!retro_set_environment || !retro_init) {
        fprintf(stderr, "Invalid Libretro core: missing required symbols.\n");
        dlclose(handle);
        return EXIT_FAILURE;
    }

    /* Register environment callback and initialize core */
    retro_set_environment(core_environment_callback);
    retro_init();

    // melonDS registers its options when content is first opened, before it
    // creates a console. A probe exits in that registration callback.
    if (probe_only && !options_found && argc == 4)
    {
        struct retro_system_info info = {0};
        struct retro_game_info game = {0};
        void (*get_info)(struct retro_system_info *) = dlsym(handle, "retro_get_system_info");
        bool (*load_game)(const struct retro_game_info *) = dlsym(handle, "retro_load_game");
        if (!get_info || !load_game)
        {
            return EXIT_FAILURE;
        }
        get_info(&info);
        game.path = argv[3];
        if (!info.need_fullpath)
        {
            FILE *content = fopen(game.path, "rb");
            if (!content || fseek(content, 0, SEEK_END) != 0)
            {
                return EXIT_FAILURE;
            }
            const long size = ftell(content);
            if (size <= 0 || fseek(content, 0, SEEK_SET) != 0)
            {
                fclose(content);
                return EXIT_FAILURE;
            }
            void *bytes = malloc((size_t)size);
            if (!bytes || fread(bytes, 1, (size_t)size, content) != (size_t)size)
            {
                fclose(content);
                free(bytes);
                return EXIT_FAILURE;
            }
            fclose(content);
            game.data = bytes;
            game.size = (size_t)size;
        }
        load_game(&game);
        free((void *)game.data);
    }

    if (!options_found) {
        printf("No core options were registered during retro_init().\n");
        printf("(Note: Some cores only register options inside retro_load_game.)\n");
    }

    if (retro_deinit) {
        retro_deinit();
    }

    dlclose(handle);
    return EXIT_SUCCESS;
}
