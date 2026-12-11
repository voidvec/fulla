<script setup lang="ts">
import AppLogo from '../components/shared/AppLogo.vue'
import LocaleSwitcher from '../components/ui/LocaleSwitcher.vue'
import { useThemeStore } from '../stores/theme'

// "Vault door" composition: the issuer line lets users verify the issuing
// party before typing a password. Hidden when no issuer is configured.
const issuer = (import.meta.env.VITE_ISSUER as string | undefined) || ''

// v1.7.2: the auth pages sit outside AppLayout, so its sidebar toggle never
// reaches them — a login screen is exactly where a dark-mode user needs the
// switch before typing anything. Same store/pattern as AppLayout's button.
const theme = useThemeStore()
</script>

<template>
  <div class="min-h-screen flex flex-col items-center bg-page blueprint-grid">
    <!-- Machined top blade -->
    <div class="fixed inset-x-0 top-0 h-[3px] bg-brand-600 z-10" />

    <main class="flex-1 flex flex-col items-center justify-center w-full px-6 py-12">
      <!-- Brand row -->
      <div class="mb-7">
        <AppLogo size="lg" />
      </div>

      <!-- Auth card -->
      <div class="w-full max-w-[440px] bg-surface border border-neutral-200 rounded-auth shadow-md p-9 pb-[30px]">
        <slot />
      </div>

      <!-- Issuer verification line -->
      <p
        v-if="issuer"
        class="mt-6 font-mono text-xs text-neutral-500 tabular-nums"
      >
        <span class="font-semibold text-neutral-600">issuer</span> &middot; {{ issuer }}
      </p>

      <!-- Legal line + locale switcher + theme toggle -->
      <div class="mt-2.5 flex items-center justify-center gap-3">
        <p class="text-xs text-neutral-400">
          {{ $t('authLayout.tagline') }}
        </p>
        <LocaleSwitcher />
        <button
          class="p-1.5 rounded-ctl text-neutral-400 hover:text-neutral-600 hover:bg-neutral-100 transition-colors
                 focus-visible:outline-none focus-visible:ring-[3px] focus-visible:ring-ring"
          :aria-label="theme.mode === 'dark' ? $t('appLayout.switchToLightTheme') : $t('appLayout.switchToDarkTheme')"
          :title="theme.mode === 'dark' ? $t('appLayout.switchToLightTheme') : $t('appLayout.switchToDarkTheme')"
          @click="theme.toggle()"
        >
          <svg
            class="w-4 h-4"
            viewBox="0 0 16 16"
            fill="currentColor"
            aria-hidden="true"
          >
            <path
              v-if="theme.mode === 'dark'"
              fill-rule="evenodd"
              d="M8 1a.75.75 0 01.75.75v1.5a.75.75 0 01-1.5 0v-1.5A.75.75 0 018 1zm0 10.5a3.5 3.5 0 100-7 3.5 3.5 0 000 7zm4.95-7.95a.75.75 0 010 1.06l-1.06 1.06a.75.75 0 11-1.06-1.06l1.06-1.06a.75.75 0 011.06 0zM8 14.5a.75.75 0 01-.75-.75v-1.5a.75.75 0 011.5 0v1.5a.75.75 0 01-.75.75zM3.05 4.55a.75.75 0 011.06 0l1.06 1.06A.75.75 0 114.11 6.67L3.05 5.61a.75.75 0 010-1.06zM3.5 8.75a.75.75 0 000-1.5H2a.75.75 0 000 1.5h1.5zm9.5 0a.75.75 0 000-1.5h1.5a.75.75 0 010 1.5H13zM4.11 9.39a.75.75 0 011.06 1.06l-1.06 1.06a.75.75 0 11-1.06-1.06l1.06-1.06zm7.78 0 1.06 1.06a.75.75 0 11-1.06 1.06l-1.06-1.06a.75.75 0 111.06-1.06z"
            />
            <path
              v-else
              fill-rule="evenodd"
              d="M9.598 1.591a.748.748 0 01.785-.175 7.001 7.001 0 1010.467 7.467 7 7 0 00-10.467-7.467.75.75 0 01-.785-.175z"
              clip-rule="evenodd"
              transform="scale(0.7)"
            />
          </svg>
        </button>
      </div>
    </main>
  </div>
</template>
