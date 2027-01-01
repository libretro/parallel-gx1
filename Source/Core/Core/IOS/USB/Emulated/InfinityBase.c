/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stddef.h>
#include <string.h>

#include <crypto/crypto.h>
#include <lrc_hash.h>

#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Core/IOS/USB/Emulated/InfinityBase.h"

/* From https://disneyinfinity.fandom.com/wiki/Model_Numbers */
static const struct
{
   uint32_t number;
   const char *name;
} infinity_figure_list[] = {
   { 0x0F4241, "The Incredibles - Mr. Incredible" },
   { 0x0F4242, "Monsters University - Sulley" },
   { 0x0F4243, "Pirates of the Caribbean - Jack Sparrow" },
   { 0x0F4244, "The Lone Ranger - The Lone Ranger" },
   { 0x0F4245, "The Lone Ranger - Tonto" },
   { 0x0F4246, "Cars - Lightning McQueen" },
   { 0x0F4247, "Cars - Holley Shiftwell" },
   { 0x0F4248, "Toy Story - Buzz Lightyear" },
   { 0x0F4249, "Toy Story - Jessie" },
   { 0x0F424A, "Monsters University - Mike Wazowski" },
   { 0x0F424B, "The Incredibles - Mrs. Incredible" },
   { 0x0F424C, "Pirates of the Caribbean - Barbossa" },
   { 0x0F424D, "Pirates of the Caribbean - Davy Jones" },
   { 0x0F424E, "Monsters University - Randy" },
   { 0x0F424F, "The Incredibles - Syndrome" },
   { 0x0F4250, "Toy Story - Woody" },
   { 0x0F4251, "Cars - Mater" },
   { 0x0F4252, "The Incredibles - Dash" },
   { 0x0F4253, "The Incredibles - Violet" },
   { 0x0F4254, "Cars - Francesco Bernoulli" },
   { 0x0F4255, "Fantasia - Sorcerer's Apprentice Mickey" },
   { 0x0F4256, "The Nightmare Before Christmas - Jack Skellington" },
   { 0x0F4257, "Tangled - Rapunzel" },
   { 0x0F4258, "Frozen - Anna" },
   { 0x0F4259, "Frozen - Elsa" },
   { 0x0F425A, "Phineas and Ferb - Phineas Flynn" },
   { 0x0F425B, "Phineas and Ferb - Agent P" },
   { 0x0F425C, "Wreck-It Ralph - Wreck-It Ralph" },
   { 0x0F425D, "Wreck-It Ralph - Vanellope von Schweetz" },
   { 0x0F425E, "The Incredibles - Mr. Incredible (Crystal)" },
   { 0x0F425F, "Pirates of the Caribbean - Jack Sparrow (Crystal)" },
   { 0x0F4260, "Monsters University - Sulley (Crystal)" },
   { 0x0F4261, "Cars - Lightning McQueen (Crystal)" },
   { 0x0F4262, "The Lone Ranger - The Lone Ranger (Crystal)" },
   { 0x0F4263, "Toy Story - Buzz Lightyear (Crystal)" },
   { 0x0F4264, "Phineas and Ferb - Agent P (Crystal)" },
   { 0x0F4265, "Fantasia - Sorcerer's Apprentice Mickey (Crystal)" },
   { 0x0F4266, "Toy Story - Buzz Lightyear (Glowing)" },
   { 0x1E8481, "The Incredibles - Pirates of the Caribbean - Monsters University Play Set" },
   { 0x1E8482, "The Lone Ranger Play Set" },
   { 0x1E8483, "Cars Play Set" },
   { 0x1E8484, "Toy Story in Space Play Set" },
   { 0x2DC6C3, "Bolt - Bolt's Super Strength - Ability" },
   { 0x2DC6C4, "Wreck-it Ralph - Ralph's Power of Destruction - Ability" },
   { 0x2DC6C5, "Fantasia - Chernabog's Power - Ability" },
   { 0x2DC6C6, "Cars - C.H.R.O.M.E. Damage Increaser - Ability" },
   { 0x2DC6C7, "Phineas and Ferb - Dr. Doofenshmirtz's Damage-Inator! - Ability" },
   { 0x2DC6C8, "Frankenweenie - Electro-Charge - Ability" },
   { 0x2DC6C9, "Wreck-It Ralph - Fix-It Felix's Repair Power - Ability" },
   { 0x2DC6CA, "Tangled - Rapunzel's Healing - Ability" },
   { 0x2DC6CB, "Cars - C.H.R.O.M.E. Armor Shield - Ability" },
   { 0x2DC6CC, "Toy Story - Star Command Shield - Ability" },
   { 0x2DC6CD, "The Incredibles - Violet's Force Field - Ability" },
   { 0x2DC6CE, "Pirates of the Caribbean - Pieces of Eight - Ability" },
   { 0x2DC6CF, "DuckTales - Scrooge McDuck's Lucky Dime - Ability" },
   { 0x2DC6D0, "TRON - User Control Disc - Ability" },
   { 0x2DC6D1, "Fantasia - Mickey's Sorcerer Hat - Ability" },
   { 0x2DC6FE, "Toy Story - Emperor Zurg's Wrath - Ability" },
   { 0x2DC6FF, "The Sword in the Stone - Merlin's Summon - Ability" },
   { 0x3D0912, "Mickey Mouse Universe - Mickey's Car - Toy (Vehicle)" },
   { 0x3D0913, "Cinderella - Cinderella's Coach - Toy (Vehicle)" },
   { 0x3D0914, "The Muppets - Electric Mayhem Bus - Toy (Vehicle)" },
   { 0x3D0915, "101 Dalmatians - Cruella De Vil's Car - Toy (Vehicle)" },
   { 0x3D0916, "Toy Story - Pizza Planet Delivery Truck - Toy (Vehicle)" },
   { 0x3D0917, "Monsters, Inc. - Mike's New Car - Toy (Vehicle)" },
   { 0x3D0919, "Disney Parks - Disney Parks Parking Lot Tram - Toy (Vehicle)" },
   { 0x3D091A, "Peter Pan, Disney Parks - Jolly Roger - Toy (Aircraft)" },
   { 0x3D091B, "Dumbo, Disney Parks - Dumbo the Flying Elephant - Toy (Aircraft)" },
   { 0x3D091C, "Bolt - Calico Helicopter - Toy (Aircraft)" },
   { 0x3D091D, "Tangled - Maximus - Toy (Mount)" },
   { 0x3D091E, "Brave - Angus - Toy (Mount)" },
   { 0x3D091F, "Aladdin - Abu the Elephant - Toy (Mount)" },
   { 0x3D0920, "The Adventures of Ichabod and Mr. Toad - Headless Horseman's Horse - Toy (Mount)" },
   { 0x3D0921, "Beauty and the Beast - Phillipe - Toy (Mount)" },
   { 0x3D0922, "Mulan - Khan - Toy (Mount)" },
   { 0x3D0923, "Tarzan - Tantor - Toy (Mount)" },
   { 0x3D0924, "Mulan - Dragon Firework Cannon - Toy (Weapon)" },
   { 0x3D0925, "Lilo & Stitch - Stitch's Blaster - Toy (Weapon)" },
   { 0x3D0926, "Toy Story, Disney Parks - Toy Story Mania Blaster - Toy (Weapon)" },
   { 0x3D0927, "Alice in Wonderland - Flamingo Croquet Mallet - Toy (Weapon)" },
   { 0x3D0928, "Up - Carl Fredricksen's Cane - Toy (Weapon)" },
   { 0x3D0929, "Lilo & Stitch - Hangin' Ten Stitch With Surfboard - Toy (Hoverboard)" },
   { 0x3D092A, "Condorman - Condorman Glider - Toy (Glider)" },
   { 0x3D092B, "WALL-E - WALL-E's Fire Extinguisher - Toy (Jetpack)" },
   { 0x3D092C, "TRON - On the Grid - Customization (Terrain)" },
   { 0x3D092D, "WALL-E - WALL-E's Collection - Customization (Terrain)" },
   { 0x3D092E, "Wreck-It Ralph - King Candy's Dessert Toppings - Customization (Terrain)" },
   { 0x3D0930, "Frankenweenie - Victor's Experiments - Customization (Terrain)" },
   { 0x3D0931,
      "The Nightmare Before Christmas - Jack's Scary Decorations - Customization (Terrain)" },
   { 0x3D0933, "Frozen - Frozen Flourish - Customization (Terrain)" },
   { 0x3D0934, "Tangled - Rapunzel's Kingdom - Customization (Terrain)" },
   { 0x3D0935, "TRON - TRON Interface - Customization (Skydome)" },
   { 0x3D0936, "WALL-E - Buy N Large Atmosphere - Customization (Skydome)" },
   { 0x3D0937, "Wreck-It Ralph - Sugar Rush Sky - Customization (Skydome)" },
   { 0x3D093A, "The Nightmare Before Christmas - Halloween Town Sky - Customization (Skydome)" },
   { 0x3D093C, "Frozen - Chill in the Air - Customization (Skydome)" },
   { 0x3D093D, "Tangled - Rapunzel's Birthday Sky - Customization (Skydome)" },
   { 0x3D0940, "Toy Story, Disney Parks - Astro Blasters Space Cruiser - Toy (Vehicle)" },
   { 0x3D0941, "Finding Nemo - Marlin's Reef - Customization (Terrain)" },
   { 0x3D0942, "Finding Nemo - Nemo's Seascape - Customization (Skydome)" },
   { 0x3D0943, "Alice in Wonderland - Alice's Wonderland - Customization (Terrain)" },
   { 0x3D0944, "Alice in Wonderland - Tulgey Wood - Customization (Skydome)" },
   { 0x3D0945, "Phineas and Ferb - Tri-State Area Terrain - Customization (Terrain)" },
   { 0x3D0946, "Phineas and Ferb - Danville Sky - Customization (Skydome)" },
};

/* Hashed ahead of a figure's first 7 octets for its key: "(c) Disney 2013" and more */
static const uint8_t infinity_sha1_constant[31] = {
   0xAF, 0x62, 0xD2, 0xEC, 0x04, 0x91, 0x96, 0x8C, 0xC5, 0x2A, 0x1A, 0x71, 0x65, 0xF8, 0x65, 0xFE,
   0x28, 0x63, 0x29, 0x20, 0x44, 0x69, 0x73, 0x6e, 0x65, 0x79, 0x20, 0x32, 0x30, 0x31, 0x33};

#define INFINITY_SCRAMBLE_MASK 0x8E55AA1B3999E8AAULL

void infinity_base_init(infinity_base_t *base)
{
   unsigned i;
   memset(base, 0, sizeof(*base));
   for (i = 0; i < INFINITY_UI_POSITIONS; i++)
      base->figures[i].order_added = 255;
   infinity_queries_init(&base->added_removed, 16);
}

void infinity_base_deinit(infinity_base_t *base)
{
   unsigned i;
   for (i = 0; i < INFINITY_UI_POSITIONS; i++)
      rfile_close(base->figures[i].file);
   infinity_queries_free(&base->added_removed);
   memset(base, 0, sizeof(*base));
}

static uint8_t infinity_checksum(const uint8_t *data, unsigned count)
{
   unsigned checksum = 0;
   unsigned i;
   for (i = 0; i < count; i++)
      checksum += data[i];
   return (uint8_t)checksum;
}

static void infinity_figure_save(infinity_figure_t *figure)
{
   if (!figure->file)
      return;
   rfile_seek(figure->file, 0, RETRO_VFS_SEEK_POSITION_START);
   rfile_write(figure->file, figure->data, INFINITY_FIGURE_SIZE);
}

/* The AES key of the figure whose first 7 octets are id: the first 16 octets of a SHA-1, each
 * 4 reversed */
static void infinity_figure_key(const uint8_t *id, uint8_t *key)
{
   uint8_t sha1_data[sizeof(infinity_sha1_constant) + 7];
   uint8_t digest[20];
   unsigned i;
   int x;

   memcpy(sha1_data, infinity_sha1_constant, sizeof(infinity_sha1_constant));
   memcpy(sha1_data + sizeof(infinity_sha1_constant), id, 7);
   SHA1Digest(sha1_data, sizeof(sha1_data), digest);
   for (i = 0; i < 4; i++)
   {
      for (x = 3; x >= 0; x--)
         key[(3 - x) + (i * 4)] = digest[x + (i * 4)];
   }
}

/* In the added/removed response: 1 for the hexagon, 2 for player 1 and their abilities, 3 for
 * player 2 and theirs; 0 for none */
static uint8_t infinity_base_position(enum infinity_ui_position position)
{
   switch (position)
   {
      case INFINITY_UI_HEXAGON_DISC_ONE:
      case INFINITY_UI_HEXAGON_DISC_TWO:
      case INFINITY_UI_HEXAGON_DISC_THREE:
         return 1;
      case INFINITY_UI_PLAYER_ONE:
      case INFINITY_UI_P1_ABILITY_ONE:
      case INFINITY_UI_P1_ABILITY_TWO:
         return 2;
      case INFINITY_UI_PLAYER_TWO:
      case INFINITY_UI_P2_ABILITY_ONE:
      case INFINITY_UI_P2_ABILITY_TWO:
         return 3;
      default:
         return 0;
   }
}

const char *infinity_base_load_figure(infinity_base_t *base, const uint8_t *buf, RFILE *file,
      enum infinity_ui_position position)
{
   uint8_t key[16];
   uint8_t decrypted[16];
   struct aes_ctx ctx;
   infinity_figure_t *figure;
   infinity_query_t change;
   uint32_t number;
   uint8_t base_position;

   if ((unsigned)position >= INFINITY_UI_POSITIONS)
   {
      rfile_close(file);
      return NULL;
   }

   infinity_figure_key(buf, key);
   aes_init(&ctx, key, sizeof(key));
   aes_decrypt_block(&ctx, buf + 16, decrypted);
   number = (uint32_t)decrypted[1] << 16 | (uint32_t)decrypted[2] << 8 | decrypted[3];

   figure = &base->figures[position];
   rfile_close(figure->file);
   figure->file = file;
   memcpy(figure->data, buf, sizeof(figure->data));
   figure->present = true;
   if (figure->order_added == 255)
      figure->order_added = base->figure_order++;

   base_position = infinity_base_position(position);
   memset(&change, 0, sizeof(change));
   change.bytes[0] = 0xab;
   change.bytes[1] = 0x04;
   change.bytes[2] = base_position;
   change.bytes[3] = 0x09;
   change.bytes[4] = figure->order_added;
   change.bytes[5] = 0x00;
   change.bytes[6] = infinity_checksum(change.bytes, 6);
   infinity_queries_push_back_growing(&base->added_removed, &change);

   return infinity_base_find_figure(number);
}

const char *infinity_base_find_figure(uint32_t number)
{
   size_t i;
   for (i = 0; i < sizeof(infinity_figure_list) / sizeof(infinity_figure_list[0]); i++)
   {
      if (infinity_figure_list[i].number == number)
         return infinity_figure_list[i].name;
   }
   return "Unknown Figure";
}

bool infinity_base_has_added_removed(const infinity_base_t *base)
{
   return !infinity_queries_empty(&base->added_removed);
}

void infinity_base_pop_added_removed(infinity_base_t *base, uint8_t *reply)
{
   memcpy(reply, infinity_queries_front(&base->added_removed)->bytes, 32);
   infinity_queries_pop_front(&base->added_removed);
}

void infinity_base_do_registers(infinity_base_t *base, pointer_wrap_t *p)
{
   POINTER_WRAP_DO(p, base->random_a);
   POINTER_WRAP_DO(p, base->random_b);
   POINTER_WRAP_DO(p, base->random_c);
   POINTER_WRAP_DO(p, base->random_d);
}

void infinity_base_blank_response(uint8_t sequence, uint8_t *reply)
{
   reply[0] = 0xaa;
   reply[1] = 0x01;
   reply[2] = sequence;
   reply[3] = infinity_checksum(reply, 3);
}

void infinity_base_present_figures(const infinity_base_t *base, uint8_t sequence,
      uint8_t *reply)
{
   unsigned x = 3;
   unsigned i;
   for (i = 0; i < INFINITY_UI_POSITIONS; i++)
   {
      /* the hexagon at 0x10, player 1 at 0x20, player 2 at 0x30, plus the order added */
      const uint8_t slot = i == 0 ? 0x10 : (i < 4) ? 0x20 : 0x30;
      if (base->figures[i].present)
      {
         reply[x]     = (uint8_t)(slot + base->figures[i].order_added);
         reply[x + 1] = 0x09;
         x           += 2;
      }
   }
   reply[0] = 0xaa;
   reply[1] = (uint8_t)(x - 2);
   reply[2] = sequence;
   reply[x] = infinity_checksum(reply, x);
}

/* The figure added order_added-th, or none */
static infinity_figure_t *infinity_figure_by_order(infinity_base_t *base, uint8_t order_added)
{
   unsigned i;
   for (i = 0; i < INFINITY_UI_POSITIONS; i++)
   {
      if (base->figures[i].order_added == order_added)
         return &base->figures[i];
   }
   return NULL;
}

void infinity_base_figure_identifier(infinity_base_t *base, uint8_t fig_num, uint8_t sequence,
      uint8_t *reply)
{
   const infinity_figure_t *figure = infinity_figure_by_order(base, fig_num);
   reply[0] = 0xaa;
   reply[1] = 0x09;
   reply[2] = sequence;
   reply[3] = 0x00;
   if (figure && figure->present)
      memcpy(reply + 4, figure->data, 7);
   reply[11] = infinity_checksum(reply, 11);
}

/* Block 0 is the file's block 1, block n its block 4n, in 8 bits as the base keeps it */
static unsigned infinity_file_block(uint8_t block)
{
   return block == 0 ? 1 : (uint8_t)(block * 4u);
}

void infinity_base_query_block(infinity_base_t *base, uint8_t fig_num, uint8_t block,
      uint8_t *reply, uint8_t sequence)
{
   const infinity_figure_t *figure = infinity_figure_by_order(base, fig_num);
   const unsigned file_block       = infinity_file_block(block);
   reply[0] = 0xaa;
   reply[1] = 0x12;
   reply[2] = sequence;
   reply[3] = 0x00;
   if (figure && figure->present && file_block < INFINITY_NUM_BLOCKS)
      memcpy(reply + 4, figure->data + INFINITY_BLOCK_SIZE * file_block, INFINITY_BLOCK_SIZE);
   reply[20] = infinity_checksum(reply, 20);
}

void infinity_base_write_block(infinity_base_t *base, uint8_t fig_num, uint8_t block,
      const uint8_t *src, uint8_t *reply, uint8_t sequence)
{
   infinity_figure_t *figure = infinity_figure_by_order(base, fig_num);
   const unsigned file_block = infinity_file_block(block);
   reply[0] = 0xaa;
   reply[1] = 0x02;
   reply[2] = sequence;
   reply[3] = 0x00;
   if (figure && figure->present && file_block < INFINITY_NUM_BLOCKS)
   {
      memcpy(figure->data + INFINITY_BLOCK_SIZE * file_block, src, INFINITY_BLOCK_SIZE);
      infinity_figure_save(figure);
   }
   reply[4] = infinity_checksum(reply, 4);
}

static uint32_t infinity_rotl(uint32_t v, unsigned n)
{
   return (v << n) | (v >> (32 - n));
}

static uint32_t infinity_next(infinity_base_t *base)
{
   uint32_t a    = base->random_a;
   uint32_t b    = base->random_b;
   uint32_t c    = base->random_c;
   uint32_t ret  = infinity_rotl(base->random_b, 27);
   uint32_t temp = a + ((ret ^ 0xFFFFFFFFu) + 1);

   b   ^= infinity_rotl(c, 17);
   a    = base->random_d;
   c   += a;
   ret  = b + temp;
   a   += temp;

   base->random_c = a;
   base->random_a = b;
   base->random_b = c;
   base->random_d = ret;
   return ret;
}

static void infinity_seed(infinity_base_t *base, uint32_t seed)
{
   unsigned i;
   base->random_a = 0xF1EA5EED;
   base->random_b = seed;
   base->random_c = seed;
   base->random_d = seed;
   for (i = 0; i < 23; i++)
      infinity_next(base);
}

/* num's bits where the mask has its ones, garbage's in between, the mask's top bit first */
static uint64_t infinity_scramble(uint32_t num, uint32_t garbage)
{
   uint64_t mask = INFINITY_SCRAMBLE_MASK;
   uint64_t ret  = 0;
   unsigned i;
   for (i = 0; i < 64; i++)
   {
      ret <<= 1;
      if (mask & 1)
      {
         ret  |= num & 1;
         num >>= 1;
      }
      else
      {
         ret     |= garbage & 1;
         garbage >>= 1;
      }
      mask >>= 1;
   }
   return ret;
}

static uint32_t infinity_descramble(uint64_t num)
{
   uint64_t mask = INFINITY_SCRAMBLE_MASK;
   uint32_t ret  = 0;
   unsigned i;
   for (i = 0; i < 64; i++)
   {
      if (mask >> 63)
         ret = (ret << 1) | (uint32_t)(num & 0x01);
      num  >>= 1;
      mask <<= 1;
   }
   return ret;
}

void infinity_base_descramble_and_seed(infinity_base_t *base, const uint8_t *buf,
      uint8_t sequence, uint8_t *reply)
{
   uint64_t value = 0;
   unsigned i;
   for (i = 4; i < 12; i++)
      value = value << 8 | buf[i];
   infinity_seed(base, infinity_descramble(value));
   infinity_base_blank_response(sequence, reply);
}

void infinity_base_next_and_scramble(infinity_base_t *base, uint8_t sequence, uint8_t *reply)
{
   const uint64_t scrambled = infinity_scramble(infinity_next(base), 0);
   unsigned i;
   memset(reply, 0, 32);
   reply[0] = 0xAA;
   reply[1] = 0x09;
   reply[2] = sequence;
   for (i = 0; i < 8; i++)
      reply[3 + i] = (uint8_t)(scrambled >> (56 - 8 * i));
   reply[11] = infinity_checksum(reply, 11);
}
