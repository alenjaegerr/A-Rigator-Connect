-- Per-account A-Rigator music and LED preferences.
-- Local app preferences remain the primary fallback when Supabase is unavailable.
create table if not exists public.robot_experience_settings (
    owner_id uuid primary key references auth.users(id) on delete cascade,
    settings jsonb not null default '{"musicTrack":0,"ledEffect":"Off"}'::jsonb,
    updated_at timestamptz not null default now()
);

alter table public.robot_experience_settings enable row level security;

drop policy if exists "Users can read their own robot experience settings"
    on public.robot_experience_settings;
create policy "Users can read their own robot experience settings"
    on public.robot_experience_settings
    for select
    to authenticated
    using ((select auth.uid()) = owner_id);

drop policy if exists "Users can insert their own robot experience settings"
    on public.robot_experience_settings;
create policy "Users can insert their own robot experience settings"
    on public.robot_experience_settings
    for insert
    to authenticated
    with check ((select auth.uid()) = owner_id);

drop policy if exists "Users can update their own robot experience settings"
    on public.robot_experience_settings;
create policy "Users can update their own robot experience settings"
    on public.robot_experience_settings
    for update
    to authenticated
    using ((select auth.uid()) = owner_id)
    with check ((select auth.uid()) = owner_id);

-- Explicit grants are required for new public tables to be reachable via
-- Supabase's Data REST API; RLS still limits each user to their own row.
grant select, insert, update on public.robot_experience_settings to authenticated;
